#define LOG_TAG "Pdx217CameraAidl"

#include <android/hardware/camera/provider/2.6/ICameraProvider.h>

#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <android/hardware/camera/provider/2.6/ICameraProviderCallback.h>
#include <android/hardware/camera/device/3.5/ICameraDevice.h>
#include <android/hardware/camera/device/3.5/ICameraDeviceSession.h>
#include <android/hardware/camera/device/3.5/ICameraDeviceCallback.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <cutils/native_handle.h>
#include <fmq/AidlMessageQueue.h>
#include <fmq/MessageQueue.h>
#include <log/log.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <utility>
#include <unistd.h>
#include "Tp10FrameProbe.h"
#include "P010Preview.h"
#include "HlgRouting.h"
#include "HlgBufferIds.h"
#include "SonyStillSession.h"
#include "JpegRBridge.h"
#include "LensCompat.h"
#include "LegacyZoomAdapter.h"

namespace pdx217 {
namespace {
std::atomic<bool> gLensTagsReady{false};
namespace ap = aidl::android::hardware::camera::provider;
namespace ad = aidl::android::hardware::camera::device;
namespace ac = aidl::android::hardware::camera::common;
namespace ah = aidl::android::hardware::common;
namespace hp = android::hardware::camera::provider;
namespace hd = android::hardware::camera::device;
namespace hc = android::hardware::camera::common::V1_0;
using android::sp;
using android::hardware::Return;
using android::hardware::hidl_vec;
using android::hardware::hidl_string;
using android::hardware::hidl_handle;
using HStatus = hc::Status;
using AStatus = ndk::ScopedAStatus;
using HResultQueue = android::hardware::MessageQueue<
        uint8_t, android::hardware::kSynchronizedReadWrite>;
using AQueue = android::AidlMessageQueue<int8_t, ah::fmq::SynchronizedReadWrite>;
using ADescriptor = ah::fmq::MQDescriptor<int8_t, ah::fmq::SynchronizedReadWrite>;

constexpr size_t kQueueSize = 1024 * 1024;
constexpr size_t kMaxMetadataSize = 16 * 1024 * 1024;

AStatus fail(ac::Status status) {
    return AStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}

AStatus translate(HStatus status) {
    switch (status) {
    case HStatus::OK: return AStatus::ok();
    case HStatus::ILLEGAL_ARGUMENT: return fail(ac::Status::ILLEGAL_ARGUMENT);
    case HStatus::CAMERA_IN_USE: return fail(ac::Status::CAMERA_IN_USE);
    case HStatus::MAX_CAMERAS_IN_USE: return fail(ac::Status::MAX_CAMERAS_IN_USE);
    case HStatus::METHOD_NOT_SUPPORTED:
    case HStatus::OPERATION_NOT_SUPPORTED: return fail(ac::Status::OPERATION_NOT_SUPPORTED);
    case HStatus::CAMERA_DISCONNECTED: return fail(ac::Status::CAMERA_DISCONNECTED);
    default: return fail(ac::Status::INTERNAL_ERROR);
    }
}

AStatus transport(const Return<void>& ret, HStatus status) {
    if (!ret.isOk()) {
        ALOGE("HIDL transaction failed: %s", ret.description().c_str());
        return fail(ac::Status::INTERNAL_ERROR);
    }
    return translate(status);
}

AStatus transport(Return<HStatus> ret) {
    if (!ret.isOk()) {
        ALOGE("HIDL transaction failed: %s", ret.description().c_str());
        return fail(ac::Status::INTERNAL_ERROR);
    }
    return translate(static_cast<HStatus>(ret));
}

template <typename Out, typename In>
void copyBytes(Out& out, const In& in) {
    out.resize(in.size());
    if (in.size()) std::copy(in.begin(), in.end(), out.begin());
}

hd::V3_2::CameraMetadata toHidl(const ad::CameraMetadata& value) {
    hd::V3_2::CameraMetadata out;
    copyBytes(out, value.metadata);
    return out;
}

ad::CameraMetadata toAidl(const hd::V3_2::CameraMetadata& value) {
    ad::CameraMetadata out;
    copyBytes(out.metadata, value);
    return out;
}

bool toHidlHandle(const ah::NativeHandle& in, hidl_handle& out) {
    if (in.fds.empty() && in.ints.empty()) {
        out.setTo(nullptr, false);
        return true;
    }
    if (in.fds.size() > 1024 || in.ints.size() > 1024) return false;
    auto* h = native_handle_create(static_cast<int>(in.fds.size()),
                                   static_cast<int>(in.ints.size()));
    if (!h) return false;
    for (size_t i = 0; i < in.fds.size(); ++i) {
        h->data[i] = fcntl(in.fds[i].get(), F_DUPFD_CLOEXEC, 0);
        if (h->data[i] < 0) {
            for (size_t j = 0; j < i; ++j) ::close(h->data[j]);
            native_handle_delete(h);
            return false;
        }
    }
    for (size_t i = 0; i < in.ints.size(); ++i)
        h->data[in.fds.size() + i] = in.ints[i];
    out.setTo(h, true);
    return true;
}

bool toAidlHandle(const hidl_handle& in, ah::NativeHandle& out) {
    out = {};
    const native_handle_t* h = in.getNativeHandle();
    if (!h) return true;
    if (h->numFds < 0 || h->numFds > 1024 ||
        h->numInts < 0 || h->numInts > 1024) return false;
    for (int i = 0; i < h->numFds; ++i) {
        int fd = fcntl(h->data[i], F_DUPFD_CLOEXEC, 0);
        if (fd < 0) return false;
        out.fds.emplace_back(fd);
    }
    out.ints.assign(h->data + h->numFds, h->data + h->numFds + h->numInts);
    return true;
}

bool toHidlBuffer(const ad::StreamBuffer& in, hd::V3_2::StreamBuffer& out) {
    out.streamId = in.streamId;
    out.bufferId = static_cast<uint64_t>(in.bufferId);
    out.status = static_cast<hd::V3_2::BufferStatus>(in.status);
    return toHidlHandle(in.buffer, out.buffer) &&
           toHidlHandle(in.acquireFence, out.acquireFence) &&
           toHidlHandle(in.releaseFence, out.releaseFence);
}

bool toAidlBuffer(const hd::V3_2::StreamBuffer& in, ad::StreamBuffer& out) {
    out.streamId = in.streamId;
    out.bufferId = static_cast<int64_t>(in.bufferId);
    out.status = static_cast<ad::BufferStatus>(in.status);
    return toAidlHandle(in.buffer, out.buffer) &&
           toAidlHandle(in.acquireFence, out.acquireFence) &&
           toAidlHandle(in.releaseFence, out.releaseFence);
}

bool toHidlConfig(const ad::StreamConfiguration& in, hd::V3_5::StreamConfiguration& out,
                  bool allowHlg = false) {
    const bool explicitHlg = hlg::requested(in);
    if (in.multiResolutionInputImage ||
        (explicitHlg && (!allowHlg || !hlg::eligible(in)))) return false;
    out.streamConfigCounter = static_cast<uint32_t>(in.streamConfigCounter);
    out.v3_4.operationMode = static_cast<hd::V3_2::StreamConfigurationMode>(in.operationMode);
    out.v3_4.sessionParams = toHidl(in.sessionParams);
    out.v3_4.streams.resize(in.streams.size());
    for (size_t i = 0; i < in.streams.size(); ++i) {
        const auto& src = in.streams[i];
        if (src.width <= 0 || src.height <= 0 || src.bufferSize < 0 ||
            (!explicitHlg && static_cast<int64_t>(src.dynamicRangeProfile) != 1) ||
            static_cast<int64_t>(src.useCase) != 0 || src.groupId != -1) return false;
        for (auto mode : src.sensorPixelModesUsed) {
            if (static_cast<int32_t>(mode) != 0) return false;
        }
        auto& dst = out.v3_4.streams[i];
        auto& b = dst.v3_2;
        b.id = src.id;
        b.streamType = static_cast<decltype(b.streamType)>(src.streamType);
        b.width = static_cast<uint32_t>(src.width);
        b.height = static_cast<uint32_t>(src.height);
        b.format = static_cast<decltype(b.format)>(src.format);
        b.usage = static_cast<uint64_t>(src.usage);
        b.dataSpace = static_cast<uint32_t>(src.dataSpace);
        b.rotation = static_cast<decltype(b.rotation)>(src.rotation);
        dst.physicalCameraId = src.physicalCameraId;
        dst.bufferSize = static_cast<uint32_t>(src.bufferSize);
    }
    return !explicitHlg || hlg::applySession(in,out);
}

std::vector<ad::HalStream> toAidlConfig(const hd::V3_4::HalStreamConfiguration& in) {
    std::vector<ad::HalStream> out(in.streams.size());
    for (size_t i = 0; i < in.streams.size(); ++i) {
        const auto& src = in.streams[i];
        const auto& b = src.v3_3.v3_2;
        auto& dst = out[i];
        dst.id = b.id;
        dst.overrideFormat = static_cast<decltype(dst.overrideFormat)>(b.overrideFormat);
        dst.producerUsage = static_cast<decltype(dst.producerUsage)>(b.producerUsage);
        dst.consumerUsage = static_cast<decltype(dst.consumerUsage)>(b.consumerUsage);
        dst.maxBuffers = static_cast<int32_t>(b.maxBuffers);
        dst.overrideDataSpace = static_cast<decltype(dst.overrideDataSpace)>(src.v3_3.overrideDataSpace);
        dst.physicalCameraId = src.physicalCameraId.c_str();
        dst.supportOffline = false;
    }
    return out;
}

std::string aidlName(const std::string& name) {
    if (name.compare(0, 7, "device@") != 0) return name;
    const auto slash = name.find('/');
    if (slash == std::string::npos) return name;
    return "device@1.1" + name.substr(slash);
}

class NameRegistry {
public:
    std::string remember(const std::string& name) {
        std::lock_guard lock(mLock);
        auto mapped = aidlName(name);
        mNames[mapped] = name;
        return mapped;
    }

    std::string lookup(const std::string& name) {
        std::lock_guard lock(mLock);
        const auto it = mNames.find(name);
        return it == mNames.end() ? std::string{} : it->second;
    }
private:
    std::mutex mLock;
    std::map<std::string, std::string> mNames;
};

class ProviderCallback final : public hp::V2_6::ICameraProviderCallback {
public:
    ProviderCallback(std::shared_ptr<ap::ICameraProviderCallback> callback,
                     std::shared_ptr<NameRegistry> names)
        : mCallback(std::move(callback)), mNames(std::move(names)) {}

    Return<void> cameraDeviceStatusChange(const hidl_string& name,
            hc::CameraDeviceStatus status) override {
        auto ret = mCallback->cameraDeviceStatusChange(
                mNames->remember(name.c_str()), static_cast<ac::CameraDeviceStatus>(status));
        if (!ret.isOk()) ALOGE("Provider status callback failed");
        return {};
    }

    Return<void> torchModeStatusChange(const hidl_string& name,
            hc::TorchModeStatus status) override {
        auto ret = mCallback->torchModeStatusChange(
                mNames->remember(name.c_str()), static_cast<ac::TorchModeStatus>(status));
        if (!ret.isOk()) ALOGE("Torch status callback failed");
        return {};
    }

    Return<void> physicalCameraDeviceStatusChange(const hidl_string& name,
            const hidl_string& physical, hc::CameraDeviceStatus status) override {
        auto ret = mCallback->physicalCameraDeviceStatusChange(
                mNames->remember(name.c_str()), aidlName(physical.c_str()),
                static_cast<ac::CameraDeviceStatus>(status));
        if (!ret.isOk()) ALOGE("Physical camera status callback failed");
        return {};
    }

private:
    const std::shared_ptr<ap::ICameraProviderCallback> mCallback;
    const std::shared_ptr<NameRegistry> mNames;
};

class DeviceCallback final : public hd::V3_5::ICameraDeviceCallback {
public:
    explicit DeviceCallback(std::shared_ptr<ad::ICameraDeviceCallback> callback, bool distortionCompat)
        : mCallback(std::move(callback)), mDistortionCompat(distortionCompat),
          mResultQueue(std::make_unique<AQueue>(kQueueSize, false)) {}

    tp10probe::FrameProbe& probe() { return mTp10Probe; }
    p010preview::Bridge& preview() { return mP010Preview; }
    hlg::EncoderIds& encoderIds() { return mEncoderIds; }
    jpegr::Bridge& jpegR() { return mJpegR; }
    void setHlgBufferMode(bool enabled) { mHlgBufferMode.store(enabled); }
    void rememberZoom(uint32_t frame,const still::ZoomTranslation& z,int32_t partials) {
        if(!z.active)return;
        std::lock_guard lock(mZoomLock);
        if(mZoomFrames.size()>=256)mZoomFrames.erase(mZoomFrames.begin());
        mZoomFrames[frame]={z,partials};
    }
    void forgetZoom(uint32_t frame) {
        std::lock_guard lock(mZoomLock);
        mZoomFrames.erase(frame);
    }
    bool restoreZoom(ad::CaptureResult& out) {
        if(mDistortionCompat&&!mHlgBufferMode.load()&&!lens::distortion(out.result.metadata,true))return false;
        std::lock_guard lock(mZoomLock);
        auto it=mZoomFrames.find(uint32_t(out.frameNumber));
        if(it==mZoomFrames.end())return true;
        const auto& zoom=it->second.first;
        bool ok=zoom.legacy?legacy::result(out.result.metadata,zoom):
                            still::restoreFixedZoom(out.result.metadata,zoom);
        if(out.partialResult>=it->second.second)mZoomFrames.erase(it);
        return ok;
    }

    void setup(const sp<hd::V3_5::ICameraDeviceSession>& backend) {
        auto ret = backend->getCaptureResultMetadataQueue([&](const auto& desc) {
            auto queue = std::make_unique<HResultQueue>(desc, false);
            if (queue->isValid()) {
                std::lock_guard lock(mResultLock);
                mBackendQueue = std::move(queue);
            }
        });
        if (!ret.isOk()) ALOGW("Backend result FMQ unavailable");
    }

    void descriptor(ADescriptor* out) {
        if (mResultQueue && mResultQueue->isValid()) *out = mResultQueue->dupeDesc();
        else *out = {};
    }

    Return<void> notify(const hidl_vec<hd::V3_2::NotifyMsg>& msgs) override {
        std::vector<ad::NotifyMsg> out;
        std::vector<ad::CaptureResult> deferred;
        out.reserve(msgs.size());
        for (const auto& msg : msgs) {
            ad::NotifyMsg converted;
            switch (msg.type) {
            case hd::V3_2::MsgType::ERROR: {
                bool suppress=false,error=false;
                ad::CaptureResult pending{};
                const auto& native=msg.msg.error;
                if(native.errorCode!=hd::V3_2::ErrorCode::ERROR_BUFFER)
                    forgetZoom(native.frameNumber);
                if(mJpegR.notifyError(native.frameNumber,native.errorStreamId,native.errorCode,
                                      suppress,pending,error)) {
                    if(error) reportBufferError(pending.frameNumber,pending.outputBuffers.back().streamId);
                    deferred.push_back(std::move(pending));
                }
                if(suppress)continue;
                ad::ErrorMsg e{};
                e.frameNumber = static_cast<int32_t>(msg.msg.error.frameNumber);
                e.errorStreamId = msg.msg.error.errorStreamId;
                e.errorCode = static_cast<ad::ErrorCode>(msg.msg.error.errorCode);
                converted.set<ad::NotifyMsg::Tag::error>(e);
                break;
            }
            case hd::V3_2::MsgType::SHUTTER: {
                ad::ShutterMsg s{};
                s.frameNumber = static_cast<int32_t>(msg.msg.shutter.frameNumber);
                s.timestamp = static_cast<int64_t>(msg.msg.shutter.timestamp);
                // HIDL has no readout timestamp.
                s.readoutTimestamp = 0;
                converted.set<ad::NotifyMsg::Tag::shutter>(s);
                break;
            }
            default:
                ALOGE("Unknown HIDL notification");
                continue;
            }
            out.push_back(std::move(converted));
        }
        if (!out.empty() && !mCallback->notify(out).isOk())
            ALOGE("Device notification failed");
        if(!deferred.empty()) {
            std::lock_guard lock(mResultLock);
            sendResults(deferred);
        }
        return {};
    }

    Return<void> processCaptureResult(const hidl_vec<hd::V3_2::CaptureResult>& in) override {
        std::lock_guard lock(mResultLock);
        std::vector<ad::CaptureResult> out(in.size());
        for (size_t i = 0; i < in.size(); ++i) {
            if (!convertResult(in[i], out[i])) {
                reportFatal(in[i].frameNumber);
                return {};
            }
        }
        sendResults(out);
        return {};
    }

    Return<void> processCaptureResult_3_4(const hidl_vec<hd::V3_4::CaptureResult>& in) override {
        std::lock_guard lock(mResultLock);
        std::vector<ad::CaptureResult> out(in.size());
        for (size_t i = 0; i < in.size(); ++i) {
            const auto& src = in[i];
            auto& dst = out[i];
            if (!convertResult(src.v3_2, dst)) {
                reportFatal(src.v3_2.frameNumber);
                return {};
            }
            dst.physicalCameraMetadata.resize(src.physicalCameraMetadata.size());
            for (size_t j = 0; j < src.physicalCameraMetadata.size(); ++j) {
                const auto& p = src.physicalCameraMetadata[j];
                auto& q = dst.physicalCameraMetadata[j];
                q.physicalCameraId = p.physicalCameraId.c_str();
                if (!readMetadata(p.fmqMetadataSize, p.metadata, q.metadata)) {
                    reportFatal(src.v3_2.frameNumber);
                    return {};
                }
            }
        }
        sendResults(out);
        return {};
    }

    Return<void> requestStreamBuffers(const hidl_vec<hd::V3_5::BufferRequest>& in,
            requestStreamBuffers_cb cb) override {
        using S = hd::V3_5::BufferRequestStatus;
        hidl_vec<hd::V3_5::StreamBufferRet> out;
        for (const auto& request : in) {
            if (mHlgBufferMode.load() || mP010Preview.selected(request.streamId) ||
                mJpegR.selected(request.streamId)) {
                ALOGE("HLG/P010: HAL-managed buffers are not supported");
                cb(S::FAILED_UNKNOWN, out);
                return {};
            }
        }
        std::vector<ad::BufferRequest> requests(in.size());
        for (size_t i = 0; i < in.size(); ++i) {
            requests[i].streamId = in[i].streamId;
            requests[i].numBuffersRequested = static_cast<int32_t>(in[i].numBuffersRequested);
        }
        std::vector<ad::StreamBufferRet> response;
        ad::BufferRequestStatus status{};
        auto ret = mCallback->requestStreamBuffers(requests, &response, &status);
        if (!ret.isOk()) {
            cb(S::FAILED_UNKNOWN, out);
            return {};
        }
        out.resize(response.size());
        for (size_t i = 0; i < response.size(); ++i) {
            const auto& src = response[i];
            auto& dst = out[i];
            dst.streamId = src.streamId;
            if (src.val.getTag() == ad::StreamBuffersVal::Tag::error) {
                dst.val.error(static_cast<hd::V3_5::StreamBufferRequestError>(
                        src.val.get<ad::StreamBuffersVal::Tag::error>()));
            } else {
                const auto& buffers = src.val.get<ad::StreamBuffersVal::Tag::buffers>();
                hidl_vec<hd::V3_2::StreamBuffer> converted;
                converted.resize(buffers.size());
                for (size_t j = 0; j < buffers.size(); ++j) {
                    if (!toHidlBuffer(buffers[j], converted[j])) {
                        // Return every issued buffer if handle conversion fails.
                        std::vector<ad::StreamBuffer> unused;
                        for (auto& stream : response) {
                            if (stream.val.getTag() == ad::StreamBuffersVal::Tag::buffers) {
                                auto& issued = stream.val.get<ad::StreamBuffersVal::Tag::buffers>();
                                for (auto& b : issued) {
                                    b.releaseFence = std::move(b.acquireFence);
                                    b.acquireFence = {};
                                    unused.push_back(std::move(b));
                                }
                            }
                        }
                        if (!unused.empty()) (void)mCallback->returnStreamBuffers(unused);
                        cb(S::FAILED_UNKNOWN, {});
                        return {};
                    }
                }
                for (const auto& b : buffers) mTp10Probe.remember(b);
                dst.val.buffers(std::move(converted));
            }
        }
        cb(static_cast<S>(status), out);
        return {};
    }

    Return<void> returnStreamBuffers(const hidl_vec<hd::V3_2::StreamBuffer>& in) override {
        for (const auto& buffer : in) {
            if (mHlgBufferMode.load() || mP010Preview.selected(buffer.streamId) ||
                mJpegR.selected(buffer.streamId)) {
                ALOGE("HLG/P010: unexpected HAL-managed buffer return");
                reportFatal(0);
                return {};
            }
        }
        std::vector<ad::StreamBuffer> out(in.size());
        for (size_t i = 0; i < in.size(); ++i) {
            if (!toAidlBuffer(in[i], out[i])) {
                reportFatal(0);
                return {};
            }
        }
        if (!mCallback->returnStreamBuffers(out).isOk())
            ALOGE("Return stream buffers failed");
        return {};
    }

private:
    bool readMetadata(uint64_t size, const hd::V3_2::CameraMetadata& data,
                      ad::CameraMetadata& out) {
        if (!size) {
            if (data.size() > kMaxMetadataSize) return false;
            out = toAidl(data);
            return true;
        }
        if (size > kMaxMetadataSize || !mBackendQueue ||
            size > mBackendQueue->availableToRead()) return false;
        out.metadata.resize(static_cast<size_t>(size));
        return mBackendQueue->read(
                reinterpret_cast<uint8_t*>(out.metadata.data()), static_cast<size_t>(size));
    }

    void traceNativeLens(const ad::CaptureResult& out) {
        if(out.result.metadata.empty() || (out.frameNumber>=3 && out.frameNumber%30))return;
        auto m=hlg::readMetadata(out.result.metadata.data(),out.result.metadata.size());
        if(!m)return;
        camera_metadata_entry_t e{};
        std::string id;
        if(!find_camera_metadata_entry(m.get(),ANDROID_LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID,&e)&&
           e.type==TYPE_BYTE&&e.count>=2&&e.count<=32&&e.data.u8[e.count-1]==0)
            id.assign(reinterpret_cast<const char*>(e.data.u8),e.count-1);
        auto getFloat=[&](uint32_t tag) {
            return jpegr::entry(m.get(),tag,TYPE_FLOAT,1,e)?e.data.f[0]:-1.f;
        };
        const float sony=getFloat(hlg::kSonyFocalLength);
        const float focal=getFloat(ANDROID_LENS_FOCAL_LENGTH);
        const float ratio=getFloat(ANDROID_CONTROL_ZOOM_RATIO);
        if(id.empty()&&sony<0&&focal<0)return;
        int32_t crop[4]={-1,-1,-1,-1};
        if(jpegr::entry(m.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,4,e))
            std::copy_n(e.data.i32,4,crop);
        ALOGI("Native lens result: frame=%d partial=%d physical=%s focal=%g sony=%g zoom=%g crop=%d,%d,%d,%d",
              out.frameNumber,out.partialResult,id.c_str(),focal,sony,ratio,
              crop[0],crop[1],crop[2],crop[3]);
    }

    bool convertResult(const hd::V3_2::CaptureResult& in, ad::CaptureResult& out) {
        out.frameNumber = static_cast<int32_t>(in.frameNumber);
        out.partialResult = static_cast<int32_t>(in.partialResult);
        if (!readMetadata(in.fmqResultSize, in.result, out.result)) return false;
        traceNativeLens(out);
        if (!toAidlBuffer(in.inputBuffer, out.inputBuffer)) return false;
        out.outputBuffers.resize(in.outputBuffers.size());
        for (size_t i = 0; i < in.outputBuffers.size(); ++i) {
            const auto& b=in.outputBuffers[i];
            auto& result=out.outputBuffers[i];
            if (!toAidlBuffer(b,result)) return false;
            uint64_t clientId=0;
            if (!mEncoderIds.finish(in.frameNumber,b.streamId,b.bufferId,clientId)) {
                ALOGE("HLG10 native encoder: unmatched result frame=%u stream=%d id=%llu",
                      in.frameNumber,b.streamId,static_cast<unsigned long long>(b.bufferId));
                return false;
            }
            if (clientId!=b.bufferId) {
                result.bufferId=static_cast<int64_t>(clientId);
                if (in.frameNumber<3)
                    ALOGI("HLG10 native encoder: restored frame=%u stream=%d id=%llu",
                          in.frameNumber,b.streamId,static_cast<unsigned long long>(clientId));
            }
        }
        for (size_t i = 0; i < in.outputBuffers.size(); ++i)
            mTp10Probe.onResult(in.outputBuffers[i], out.outputBuffers[i], in.frameNumber);
        for (size_t i = 0; i < in.outputBuffers.size(); ++i) {
            bool conversionError = false;
            if (!mP010Preview.finish(in.frameNumber, in.outputBuffers[i],
                                     out.outputBuffers[i], conversionError)) return false;
            if (conversionError) {
                ad::ErrorMsg error{};
                error.frameNumber = static_cast<int32_t>(in.frameNumber);
                error.errorStreamId = in.outputBuffers[i].streamId;
                error.errorCode = ad::ErrorCode::ERROR_BUFFER;
                ad::NotifyMsg msg;
                msg.set<ad::NotifyMsg::Tag::error>(error);
                std::vector<ad::NotifyMsg> messages;
                messages.push_back(std::move(msg));
                (void)mCallback->notify(messages);
            }
        }
        bool jpegError=false;
        if(!mJpegR.finish(in,out,jpegError))return false;
        if(jpegError)reportBufferError(out.frameNumber,out.outputBuffers.back().streamId);
        return restoreZoom(out);
    }

    void reportBufferError(int32_t frame,int32_t stream) {
        ad::ErrorMsg error{};
        error.frameNumber=frame;
        error.errorStreamId=stream;
        error.errorCode=ad::ErrorCode::ERROR_BUFFER;
        ad::NotifyMsg msg;
        msg.set<ad::NotifyMsg::Tag::error>(error);
        std::vector<ad::NotifyMsg> messages;
        messages.push_back(std::move(msg));
        (void)mCallback->notify(messages);
    }

    int64_t writeMetadata(ad::CameraMetadata& m) {
        if (!mResultQueue || !mResultQueue->isValid() || m.metadata.empty()) return 0;
        const auto size = m.metadata.size();
        if (!mResultQueue->write(reinterpret_cast<const int8_t*>(m.metadata.data()), size))
            return 0;
        m.metadata.clear();
        return static_cast<int64_t>(size);
    }

    void sendResults(std::vector<ad::CaptureResult>& out) {
        if(mJpegR.active())out.erase(std::remove_if(out.begin(),out.end(),[](const auto& r){
            return r.result.metadata.empty()&&r.physicalCameraMetadata.empty()&&
                   r.outputBuffers.empty()&&r.inputBuffer.streamId==-1;
        }),out.end());
        if(out.empty())return;
        for (auto& result : out) {
            result.fmqResultSize = writeMetadata(result.result);
            for (auto& p : result.physicalCameraMetadata)
                p.fmqMetadataSize = writeMetadata(p.metadata);
        }
        if (!mCallback->processCaptureResult(out).isOk()) {
            ALOGE("Capture result callback failed");
        }
    }

    void reportFatal(uint32_t frame) {
        ALOGE("Cannot translate capture buffer or result metadata for frame %u", frame);
        ad::ErrorMsg error{};
        error.frameNumber = static_cast<int32_t>(frame);
        error.errorStreamId = -1;
        error.errorCode = ad::ErrorCode::ERROR_DEVICE;
        ad::NotifyMsg msg;
        msg.set<ad::NotifyMsg::Tag::error>(error);
        std::vector<ad::NotifyMsg> messages;
        messages.push_back(std::move(msg));
        (void)mCallback->notify(messages);
    }

    const std::shared_ptr<ad::ICameraDeviceCallback> mCallback;
    const bool mDistortionCompat;
    std::unique_ptr<HResultQueue> mBackendQueue;
    const std::unique_ptr<AQueue> mResultQueue;
    std::mutex mResultLock;
    tp10probe::FrameProbe mTp10Probe;
    p010preview::Bridge mP010Preview;
    hlg::EncoderIds mEncoderIds;
    jpegr::Bridge mJpegR;
    std::mutex mZoomLock;
    std::map<uint32_t,std::pair<still::ZoomTranslation,int32_t>> mZoomFrames;
    std::atomic<bool> mHlgBufferMode{false};
};

class CameraSession final : public ad::BnCameraDeviceSession {
public:
    CameraSession(sp<hd::V3_5::ICameraDeviceSession> backend, sp<DeviceCallback> callback,
                  bool allowHlg, bool logicalRear, float defaultFocal,jpegr::Calibration jpegCal,
                  still::ZoomGeometry zoomGeometry,std::vector<jpegr::Calibration> physicalCal,
                  bool lensReady,bool distortionCompat,int physicalIndex)
        : mBackend(std::move(backend)), mCallback(std::move(callback)),
          mAllowHlg(allowHlg), mLogicalRear(logicalRear), mDefaultFocal(defaultFocal),
          mJpegCal(jpegCal), mPhysicalCal(std::move(physicalCal)), mZoomGeometry(zoomGeometry),
          mSessionFocal(defaultFocal), mLensReady(lensReady), mDistortionCompat(distortionCompat), mPhysicalIndex(physicalIndex),
          mRequestQueue(std::make_unique<AQueue>(kQueueSize, false)) {}

    ~CameraSession() override { (void)closeBackend(); }

    AStatus close() override {
        return closeBackend();
    }

    AStatus configureStreams(const ad::StreamConfiguration& config,
                             std::vector<ad::HalStream>* out) override {
        if (mClosed.load()) return fail(ac::Status::CAMERA_DISCONNECTED);
        std::lock_guard lock(mRequestLock);
        if (!mCallback->preview().canConfigure(config) || !mCallback->encoderIds().idle() ||
            !mCallback->jpegR().idle())
            return fail(ac::Status::OPERATION_NOT_SUPPORTED);
        const bool explicitHlg = hlg::requested(config);
        for (const auto& stream:config.streams) {
            if (mHlgStreams.count(stream.id) || mCallback->preview().selected(stream.id)) {
                const auto previous=mHlgClientStreams.find(stream.id);
                if (!explicitHlg || !mHlgActive || previous==mHlgClientStreams.end() ||
                    !hlg::sameClientStream(previous->second,stream) ||
                    (hlg::nativeEncoder(stream)!=(mNativeEncoders.count(stream.id)!=0))) {
                    ALOGW("HLG10 reconfigure: incompatible retained stream id=%d",stream.id);
                    return fail(ac::Status::OPERATION_NOT_SUPPORTED);
                }
            }
        }
        hd::V3_5::StreamConfiguration translated;
        if (mHlgFailed)
            return fail(ac::Status::OPERATION_NOT_SUPPORTED);
        if (!toHidlConfig(config, translated, mAllowHlg))
            return fail(ac::Status::ILLEGAL_ARGUMENT);
        jpegr::Route jpegRoute;
        float sessionFocal=mDefaultFocal;
        const auto selected=mLensReady&&!explicitHlg?lens::select(translated.v3_4.sessionParams):lens::Selection{};
        if(selected.active()&&!lens::session(translated.v3_4.sessionParams,selected))
            return fail(ac::Status::ILLEGAL_ARGUMENT);
        if(!explicitHlg&&(mLensReady||mPhysicalIndex>=0)&&!selected.active()&&
           !lens::stripSessionZoom(translated.v3_4.sessionParams))
            return fail(ac::Status::ILLEGAL_ARGUMENT);
        if(mLogicalRear&&!explicitHlg) {
            const float requested=jpegr::sessionFocal(translated.v3_4.sessionParams,mDefaultFocal);
            if(jpegr::byFocal(mPhysicalCal,requested))sessionFocal=requested;
        }
        bool repairedFocal = false;
        if ((mLogicalRear || mDefaultFocal > 0) && !explicitHlg &&
            !still::completeFocalLength(translated.v3_4.sessionParams, sessionFocal, repairedFocal))
            return fail(ac::Status::ILLEGAL_ARGUMENT);
        jpegr::Calibration selectedCal;
        if(jpegr::requested(config)) {
            selectedCal=jpegr::sessionCalibration(mJpegCal,mPhysicalCal,
                                                   translated.v3_4.sessionParams,mLogicalRear);
            if(!jpegr::enabled()||!selectedCal.valid||mNextJpegRawId==INT32_MAX||
               !jpegr::route(config,translated,mNextJpegRawId++,false,jpegRoute)) {
                ALOGW("JPEG_R: unsupported RAW calibration or stream combination");
                return fail(ac::Status::OPERATION_NOT_SUPPORTED);
            }
            ALOGI("JPEG_R calibration: focal=%g sensor=%s white=%g CFA=%u,%u,%u,%u",
                  selectedCal.focal,selectedCal.physicalId.c_str(),selectedCal.sensor.white,
                  unsigned(selectedCal.sensor.channels[0]),unsigned(selectedCal.sensor.channels[1]),
                  unsigned(selectedCal.sensor.channels[2]),unsigned(selectedCal.sensor.channels[3]));
        }
        // Keep hidden configuration-only streams distinct from framework stream IDs.
        if (explicitHlg || mHlgActive) for (const auto& stream:config.streams)
            if (stream.id>=kHiddenStreamStart) return fail(ac::Status::ILLEGAL_ARGUMENT);
        if (explicitHlg && config.streams.size()==1) {
            if (mNextHiddenStreamId==INT32_MAX) return fail(ac::Status::INTERNAL_ERROR);
            translated.v3_4.streams[1].v3_2.id=mNextHiddenStreamId++;
            ALOGI("HLG10 hidden stream: id=%d size=%ux%u",
                  translated.v3_4.streams[1].v3_2.id,
                  unsigned(translated.v3_4.streams[1].v3_2.width),
                  unsigned(translated.v3_4.streams[1].v3_2.height));
        }
        if (mLogicalRear && !explicitHlg) for (const auto& stream:config.streams) {
            ALOGI("Still config: id=%d %dx%d fmt=0x%x ds=0x%x usage=0x%llx profile=%lld",
                  stream.id,stream.width,stream.height,unsigned(stream.format),unsigned(stream.dataSpace),
                  static_cast<unsigned long long>(stream.usage),
                  static_cast<long long>(stream.dynamicRangeProfile));
        }
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->configureStreams_3_5(translated, [&](HStatus s, const auto& streams) {
            status = s;
            if (s == HStatus::OK) *out = toAidlConfig(streams);
        });
        if (explicitHlg && (!ret.isOk() || status != HStatus::OK))
            ALOGE("HLG10 pair: HIDL configure failed transport=%d status=%d",
                  int(ret.isOk()), int(status));
        if (ret.isOk() && status == HStatus::OK) {
            mStillFocalRepaired = repairedFocal;
            mSessionFocal=sessionFocal;
            mLensSelection=selected;
            mModernPhysical=false;
            if(selected.active())ALOGI("Lens compat: configured focal=%g ratio=%g",selected.focal(),selected.ratio);
            mLastZoom={};
            if(!mCallback->jpegR().configure(jpegRoute,selectedCal,*out)) {
                ALOGE("JPEG_R route: native RAW/JPEG setup failed");
                mHlgFailed=true;
                out->clear();
                return fail(ac::Status::OPERATION_NOT_SUPPORTED);
            }
            if (explicitHlg && !hlg::selectPublic(config,translated,*out)) {
                ALOGE("HLG10 pair: invalid stream IDs or no TP10 HLG preview");
                mHlgFailed = true;
                out->clear();
                return fail(ac::Status::OPERATION_NOT_SUPPORTED);
            }
            mCallback->probe().configure(config, *out);
            if (!mCallback->preview().configure(config,*out,explicitHlg)) {
                ALOGE("HLG10 pair: TP10 HLG negotiated, P010 output setup failed");
                mHlgFailed = true;
                out->clear();
                return fail(ac::Status::OPERATION_NOT_SUPPORTED);
            }
            mHlgActive = explicitHlg;
            mCallback->setHlgBufferMode(explicitHlg);
            mHlgRequestLogged=false;
            mHlgStreams.clear();
            mHlgClientStreams.clear();
            mNativeEncoders.clear();
            if (explicitHlg) {
                for (const auto& stream:config.streams) {
                    mHlgStreams.insert(stream.id);
                    mHlgClientStreams.emplace(stream.id,stream);
                    if (!mCallback->preview().selected(stream.id)) {
                        mNativeEncoders.emplace(stream.id,stream);
                        ALOGI("HLG10 native encoder: id=%d %dx%d TP10 passthrough",
                              stream.id,stream.width,stream.height);
                    }
                }
                ALOGI("HLG10 bridge: active public=%zu nativeEncoder=%zu",
                      mHlgStreams.size(),mNativeEncoders.size());
            }
            std::set<int32_t> nativeIds;
            for (const auto& [id,stream]:mNativeEncoders) nativeIds.insert(id);
            if (!mCallback->encoderIds().configure(nativeIds)) {
                mHlgFailed=true;
                out->clear();
                return fail(ac::Status::OPERATION_NOT_SUPPORTED);
            }
            for (const auto& stream : config.streams) {
                ALOGI("Stream %d %dx%d format=0x%x dataspace=0x%x",
                      stream.id, stream.width, stream.height,
                      static_cast<unsigned>(stream.format), static_cast<unsigned>(stream.dataSpace));
            }
        }
        return transport(ret, status);
    }

    AStatus constructDefaultRequestSettings(ad::RequestTemplate type,
                                             ad::CameraMetadata* out) override {
        if (mClosed.load()) return fail(ac::Status::CAMERA_DISCONNECTED);
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->constructDefaultRequestSettings(
                static_cast<hd::V3_2::RequestTemplate>(type), [&](HStatus s, const auto& metadata) {
            status = s;
            if (s == HStatus::OK) *out = toAidl(metadata);
        });
        if(ret.isOk()&&status==HStatus::OK&&(mLensReady||mPhysicalIndex>=0)&&!lens::defaultZoom(out->metadata))
            return fail(ac::Status::INTERNAL_ERROR);
        if(ret.isOk()&&status==HStatus::OK&&mDistortionCompat&&
           !lens::distortion(out->metadata,true))return fail(ac::Status::INTERNAL_ERROR);
        return transport(ret, status);
    }

    AStatus flush() override {
        if (mClosed.load()) return fail(ac::Status::CAMERA_DISCONNECTED);
        auto status=transport(mBackend->flush());
        if(status.isOk()&&mCallback->jpegR().active()&&!mCallback->jpegR().idle()) {
            ALOGE("JPEG_R: pending or poisoned buffer after flush");
            return fail(ac::Status::INTERNAL_ERROR);
        }
        return status;
    }

    AStatus getCaptureRequestMetadataQueue(ADescriptor* out) override {
        if (mRequestQueue && mRequestQueue->isValid()) *out = mRequestQueue->dupeDesc();
        else *out = {};
        return AStatus::ok();
    }

    AStatus getCaptureResultMetadataQueue(ADescriptor* out) override {
        mCallback->descriptor(out);
        return AStatus::ok();
    }

    AStatus isReconfigurationRequired(const ad::CameraMetadata& oldParams,
                                      const ad::CameraMetadata& newParams,
                                      bool* out) override {
        if (mClosed.load()) return fail(ac::Status::CAMERA_DISCONNECTED);
        std::lock_guard lock(mRequestLock);
        auto oldNative=toHidl(oldParams),newNative=toHidl(newParams);
        if(mLensReady||mPhysicalIndex>=0) {
            const auto oldLens=mHlgActive||!mLensReady?lens::Selection{}:lens::select(oldNative);
            const auto newLens=mHlgActive||!mLensReady?lens::Selection{}:lens::select(newNative);
            if(oldLens.active()!=newLens.active()||
               (oldLens.active()&&oldLens.index!=newLens.index)) {
                *out=true;
                ALOGI("Lens compat: reconfigure index=%d -> %d",oldLens.index,newLens.index);
                return AStatus::ok();
            }
            if(!lens::session(oldNative,oldLens)||!lens::session(newNative,newLens))
                return fail(ac::Status::ILLEGAL_ARGUMENT);
            if(!mHlgActive&&!oldLens.active()&&(!lens::stripSessionZoom(oldNative)||!lens::stripSessionZoom(newNative)))
                return fail(ac::Status::ILLEGAL_ARGUMENT);
            if(lens::equal(oldNative,newNative)) {
                *out=false;
                return AStatus::ok();
            }
        }
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->isReconfigurationRequired(
                oldNative, newNative, [&](HStatus s, bool required) {
            status = s;
            *out = required;
        });
        return transport(ret, status);
    }

    AStatus processCaptureRequest(const std::vector<ad::CaptureRequest>& requests,
                                  const std::vector<ad::BufferCache>& caches,
                                  int32_t* out) override {
        if (mClosed.load()) return fail(ac::Status::CAMERA_DISCONNECTED);
        std::lock_guard lock(mRequestLock);
        if (mHlgFailed) return fail(ac::Status::OPERATION_NOT_SUPPORTED);
        // Reject hidden backend stream IDs and duplicate outputs before submission.
        if (mHlgActive) {
            std::set<int32_t> frames;
            for (const auto& r:requests) {
                if (r.frameNumber<0 || !frames.insert(r.frameNumber).second ||
                    r.inputBuffer.streamId!=-1 || r.outputBuffers.empty() ||
                    r.outputBuffers.size()>mHlgStreams.size() ||
                    !r.physicalCameraSettings.empty())
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
                std::set<int32_t> seen;
                for (const auto& b:r.outputBuffers)
                    if (!mHlgStreams.count(b.streamId) || !seen.insert(b.streamId).second ||
                        b.bufferId<=0)
                        return fail(ac::Status::ILLEGAL_ARGUMENT);
            }
            // Buffer caches may also refer to streams removed by a prior configuration.
        }
        hidl_vec<hd::V3_4::CaptureRequest> translated;
        translated.resize(requests.size());
        std::vector<still::ZoomTranslation> zooms(requests.size());
        auto lastZoom=mLastZoom;
        for (size_t i = 0; i < requests.size(); ++i) {
            const auto& src = requests[i];
            auto& dst = translated[i];
            auto& b = dst.v3_2;
            b.frameNumber = static_cast<uint32_t>(src.frameNumber);
            b.fmqSettingsSize = 0;
            if (!readRequest(src.fmqSettingsSize, src.settings, b.settings) ||
                !toHidlBuffer(src.inputBuffer, b.inputBuffer)) {
                return fail(ac::Status::ILLEGAL_ARGUMENT);
            }
            if(!mHlgActive&&mPhysicalIndex>=0&&mStillFocalRepaired&&b.settings.size()&&
               lens::modernPhysical(b.settings))mModernPhysical=true;
            if(!mHlgActive&&mDistortionCompat&&b.settings.size()&&
               !lens::distortion(b.settings,false,mLensSelection.active()||mModernPhysical))
                return fail(ac::Status::ILLEGAL_ARGUMENT);
            if (!mHlgActive && b.settings.size() &&
                !still::normalizeObjectSelectArea(
                    b.settings, b.frameNumber == 0, mLogicalRear, mDistortionCompat))
                return fail(ac::Status::ILLEGAL_ARGUMENT);

            if (mStillFocalRepaired && b.settings.size()) {
                bool repaired = false;
                if (!still::completeFocalLength(b.settings, mSessionFocal, repaired, false))
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
            }
            if(!mHlgActive||mPhysicalIndex>=0) {
                if(b.settings.size()) {
                    const auto previous=lastZoom;
                    if(mLensSelection.active()) {
                        const auto* cal=jpegr::byFocal(mPhysicalCal,mLensSelection.focal());
                        if(!cal)return fail(ac::Status::ILLEGAL_ARGUMENT);
                        still::ZoomGeometry geometry{cal->active,cal->maxZoom,mZoomGeometry.partials,true};
                        if(!lens::request(b.settings,mLensSelection,mZoomGeometry,geometry,lastZoom))
                            return fail(ac::Status::ILLEGAL_ARGUMENT);
                    } else if(mPhysicalIndex>=0&&(mModernPhysical||mHlgActive)) {
                        if(!lens::physicalRequest(b.settings,mPhysicalIndex,mModernPhysical,mZoomGeometry,lastZoom))
                            return fail(ac::Status::ILLEGAL_ARGUMENT);
                    } else if(!mHlgActive&&(mLensReady||mPhysicalIndex>=0)) {
                        // Native clients retain backend focal selection and crop semantics.
                        if(!legacy::request(b.settings,mZoomGeometry,lastZoom))
                            return fail(ac::Status::ILLEGAL_ARGUMENT);
                    } else {
                        lastZoom={};
                    }
                    if(lastZoom.legacy&&(!previous.active||previous.ratio!=lastZoom.ratio))
                        ALOGI("Native zoom adapter: ratio=%g",lastZoom.ratio);
                    else if(lastZoom.active&&!lastZoom.legacy&&(!previous.active||previous.ratio!=lastZoom.ratio))
                        ALOGI("Still digital zoom: ratio=%g crop=%d,%d,%d,%d",
                              lastZoom.ratio,lastZoom.nativeCrop[0],lastZoom.nativeCrop[1],
                              lastZoom.nativeCrop[2],lastZoom.nativeCrop[3]);
                }
                zooms[i]=lastZoom;
            }
            if (mHlgActive && b.settings.size()) {
                if (!hlg::translate(b.settings, false))
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
                if (!mHlgRequestLogged) {
                    ALOGI("HLG10 bridge: request cinemaProfile=9 usecase=2 fps=30");
                    mHlgRequestLogged = true;
                }
            }
            if (mHlgActive && !src.physicalCameraSettings.empty())
                return fail(ac::Status::ILLEGAL_ARGUMENT);
            b.outputBuffers.resize(src.outputBuffers.size());
            for (size_t j = 0; j < src.outputBuffers.size(); ++j) {
                auto& converted=b.outputBuffers[j];
                if (!toHidlBuffer(src.outputBuffers[j],converted))
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
                const auto native=mNativeEncoders.find(converted.streamId);
                if (native!=mNativeEncoders.end() &&
                    !validateEncoderBuffer(native->second,converted.buffer.getNativeHandle()))
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
            }
            dst.physicalCameraSettings.resize(src.physicalCameraSettings.size());
            for (size_t j = 0; j < src.physicalCameraSettings.size(); ++j) {
                const auto& p = src.physicalCameraSettings[j];
                auto& q = dst.physicalCameraSettings[j];
                q.physicalCameraId = p.physicalCameraId;
                q.fmqSettingsSize = 0;
                if (!readRequest(p.fmqSettingsSize, p.settings, q.settings))
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
            }
        }
        hidl_vec<hd::V3_2::BufferCache> removed;
        removed.resize(caches.size());
        for (size_t i = 0; i < caches.size(); ++i) {
            removed[i].streamId = caches[i].streamId;
            removed[i].bufferId = static_cast<uint64_t>(caches[i].bufferId);
        }
        HStatus status = HStatus::INTERNAL_ERROR;
        *out = 0;
        mCallback->probe().forget(caches);
        for (const auto& req : requests)
            for (const auto& b : req.outputBuffers)
                mCallback->probe().rememberRequest(static_cast<uint32_t>(req.frameNumber), b);
        mCallback->preview().forget(caches);
        mCallback->jpegR().forget(caches);
        for (auto& request : translated) {
            for (auto& buffer : request.v3_2.outputBuffers) {
                if (!mCallback->encoderIds().remember(request.v3_2.frameNumber,buffer.streamId,buffer.bufferId) ||
                    !mCallback->preview().prepare(request.v3_2.frameNumber, buffer)) {
                    for (const auto& req : requests) {
                        mCallback->preview().cancel(static_cast<uint32_t>(req.frameNumber));
                        mCallback->encoderIds().cancel(static_cast<uint32_t>(req.frameNumber));
                        mCallback->jpegR().cancel(static_cast<uint32_t>(req.frameNumber));
                    }
                    return fail(ac::Status::ILLEGAL_ARGUMENT);
                }
            }
            if(!mCallback->jpegR().prepare(request)) {
                for(const auto& req:requests) {
                    mCallback->preview().cancel(static_cast<uint32_t>(req.frameNumber));
                    mCallback->encoderIds().cancel(static_cast<uint32_t>(req.frameNumber));
                    mCallback->jpegR().cancel(static_cast<uint32_t>(req.frameNumber));
                }
                return fail(ac::Status::ILLEGAL_ARGUMENT);
            }
        }
        for(size_t i=0;i<requests.size();++i)
            mCallback->rememberZoom(uint32_t(requests[i].frameNumber),zooms[i],mZoomGeometry.partials);
        auto ret = mBackend->processCaptureRequest_3_4(translated, removed,
                [&](HStatus s, uint32_t count) {
            status = s;
            *out = static_cast<int32_t>(count);
        });
        const bool submitted = ret.isOk();
        const size_t accepted = submitted && *out > 0 ? static_cast<size_t>(*out) : 0;
        if(!mHlgActive&&accepted>0&&accepted<=zooms.size())mLastZoom=zooms[accepted-1];
        for (size_t i = accepted; i < requests.size(); ++i) {
            const auto frame=static_cast<uint32_t>(requests[i].frameNumber);
            mCallback->forgetZoom(frame);
            mCallback->preview().cancel(frame,!submitted);
            mCallback->encoderIds().cancel(frame,!submitted);
            mCallback->jpegR().cancel(frame,!submitted);
        }
        if (!submitted && mHlgActive) mHlgFailed=true;
        return transport(ret, status);
    }

    AStatus signalStreamFlush(const std::vector<int32_t>& streams, int32_t counter) override {
        if (mClosed.load()) return fail(ac::Status::CAMERA_DISCONNECTED);
        auto nativeStreams=streams;
        mCallback->jpegR().hiddenFlush(nativeStreams);
        hidl_vec<int32_t> ids;
        copyBytes(ids, nativeStreams);
        auto ret = mBackend->signalStreamFlush(ids, static_cast<uint32_t>(counter));
        return transport(ret, HStatus::OK);
    }

    AStatus switchToOffline(const std::vector<int32_t>&,
                           ad::CameraOfflineSessionInfo*,
                           std::shared_ptr<ad::ICameraOfflineSession>*) override {
        return fail(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    AStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override {
        return AStatus::ok();
    }

private:
    // The native encoder must receive real TP10 gralloc buffers, never an SDR or P010 handle.
    static bool validateEncoderBuffer(const ad::Stream& stream,const native_handle_t* handle) {
        if (!handle) return true; // The backend validates its cached buffer ID.
        if (handle->numFds!=2 || handle->numInts<23 || handle->data[0]<0) return false;
        const int* fields=handle->data+handle->numFds;
        const uint64_t usage=uint64_t(uint32_t(fields[11])) |
                             (uint64_t(uint32_t(fields[12]))<<32);
        const bool valid=uint32_t(fields[0])==0x676d736d &&
                uint32_t(fields[6])==hlg::kTp10 &&
                fields[4]==stream.width && fields[5]==stream.height && fields[13]>0 &&
                (usage&hlg::kVideoEncoder)!=0 && !(usage&hlg::kProtected);
        if (!valid)
            ALOGE("HLG10 native encoder: incompatible buffer id=%d format=0x%x usage=0x%llx",
                  stream.id,unsigned(fields[6]),static_cast<unsigned long long>(usage));
        return valid;
    }

    bool readRequest(int64_t size, const ad::CameraMetadata& in,
                     hd::V3_2::CameraMetadata& out) {
        if (size == 0) {
            if (in.metadata.size() > kMaxMetadataSize) return false;
            out = toHidl(in);
            return true;
        }
        if (size < 0 || static_cast<uint64_t>(size) > kMaxMetadataSize ||
            !mRequestQueue || !mRequestQueue->isValid() ||
            static_cast<uint64_t>(size) > mRequestQueue->availableToRead()) return false;
        out.resize(static_cast<size_t>(size));
        return mRequestQueue->read(
                reinterpret_cast<int8_t*>(out.data()), static_cast<size_t>(size));
    }

    AStatus closeBackend() {
        if (mClosed.exchange(true)) return AStatus::ok();
        auto ret = mBackend->close();
        return transport(ret, HStatus::OK);
    }

    const sp<hd::V3_5::ICameraDeviceSession> mBackend;
    const sp<DeviceCallback> mCallback;
    const bool mAllowHlg;
    const bool mLogicalRear;
    const float mDefaultFocal;
    const jpegr::Calibration mJpegCal;
    const std::vector<jpegr::Calibration> mPhysicalCal;
    const still::ZoomGeometry mZoomGeometry;
    float mSessionFocal;
    const bool mLensReady;
    const bool mDistortionCompat;
    const int mPhysicalIndex;
    bool mModernPhysical=false;
    lens::Selection mLensSelection{};
    still::ZoomTranslation mLastZoom{};
    int32_t mNextJpegRawId=jpegr::kHiddenStart;
    bool mStillFocalRepaired = false;
    std::set<int32_t> mHlgStreams;
    std::map<int32_t,ad::Stream> mHlgClientStreams;
    std::map<int32_t,ad::Stream> mNativeEncoders;
    static constexpr int32_t kHiddenStreamStart=0x40000000;
    int32_t mNextHiddenStreamId=kHiddenStreamStart;
    bool mHlgActive = false;
    bool mHlgFailed = false;
    bool mHlgRequestLogged = false;
    const std::unique_ptr<AQueue> mRequestQueue;
    std::mutex mRequestLock;
    std::atomic<bool> mClosed{false};
};

class CameraDevice final : public ad::BnCameraDevice {
public:
    CameraDevice(sp<hd::V3_5::ICameraDevice> backend, bool allowHlg, int32_t hlgCameraId,
                 bool logicalRear,sp<hp::V2_6::ICameraProvider> provider)
        : mBackend(std::move(backend)), mProvider(std::move(provider)), mAllowHlg(allowHlg), mHlgCameraId(hlgCameraId),
          mLogicalRear(logicalRear) {}

    AStatus getCameraCharacteristics(ad::CameraMetadata* out) override {
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->getCameraCharacteristics([&](HStatus s, const auto& metadata) {
            status = s;
            if (s == HStatus::OK) *out = toAidl(metadata);
        });
        if (ret.isOk() && status==HStatus::OK && mAllowHlg &&
            hlg::property("vendor.camera.pdx217.hlg_framework_test")) {
            if (hlg::hasNativeHlg(out->metadata) && hlg::advertiseForTest(out->metadata))
                ALOGW("HLG10 framework test metadata enabled; not a certified capability");
            else ALOGE("HLG10 framework test metadata rejected; leaving original characteristics");
        }
        if(ret.isOk()&&status==HStatus::OK&&jpegr::enabled()&&
           jpegr::calibration(out->metadata).valid) {
            if(jpegr::advertise(out->metadata))ALOGI("JPEG_R metadata enabled for RAW capable camera");
            else ALOGE("JPEG_R native metadata rejected");
        }
        if(ret.isOk()&&status==HStatus::OK) {
            jpegr::Calibration cal; std::vector<jpegr::Calibration> physical;
            const bool ready=mLogicalRear&&readCalibrations(cal,physical)&&lensReady(physical);
            if(!lens::advertise(out->metadata,mLogicalRear,ready,gLensTagsReady.load()))ALOGE("Lens compat: metadata not extended");
        }
        return transport(ret, status);
    }

    AStatus getPhysicalCameraCharacteristics(const std::string& id,
                                             ad::CameraMetadata* out) override {
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->getPhysicalCameraCharacteristics(id,
                [&](HStatus s, const auto& metadata) {
            status = s;
            if (s == HStatus::OK) *out = toAidl(metadata);
        });
        if(ret.isOk()&&status==HStatus::OK&&!lens::advertise(out->metadata,false,false,gLensTagsReady.load()))
            ALOGE("Lens compat: physical metadata not extended");
        return transport(ret, status);
    }

    AStatus getResourceCost(ac::CameraResourceCost* out) override {
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->getResourceCost([&](HStatus s, const auto& cost) {
            status = s;
            if (s != HStatus::OK) return;
            out->resourceCost = static_cast<int32_t>(cost.resourceCost);
            out->conflictingDevices.clear();
            for (const auto& name : cost.conflictingDevices)
                out->conflictingDevices.push_back(aidlName(name.c_str()));
        });
        return transport(ret, status);
    }

    AStatus isStreamCombinationSupported(const ad::StreamConfiguration& config,
                                         bool* out) override {
        *out=false;
        const bool explicitHlg=hlg::requested(config);
        // The HIDL query also ignores stream IDs, but our translator needs unique IDs.
        const auto query=hlg::queryConfig(config);
        hd::V3_5::StreamConfiguration translated;
        if (!toHidlConfig(query, translated, mAllowHlg)) return AStatus::ok();
        jpegr::Route jpegRoute;
        jpegr::Calibration cal;
        std::vector<jpegr::Calibration> physical;
        const bool jpeg=jpegr::requested(query);
        const bool haveCal=(jpeg||(mLogicalRear&&!explicitHlg))&&readCalibrations(cal,physical);
        if(gLensTagsReady.load()&&mLogicalRear&&!explicitHlg&&haveCal&&lensReady(physical)) {
            const auto selected=lens::select(translated.v3_4.sessionParams);
            if(!lens::session(translated.v3_4.sessionParams,selected)||
               (!selected.active()&&!lens::stripSessionZoom(translated.v3_4.sessionParams)))
                return AStatus::ok();
        }
        if(jpeg) {
            if(!jpegr::enabled()||!haveCal||
               !jpegr::sessionCalibration(cal,physical,translated.v3_4.sessionParams,mLogicalRear).valid||
               !jpegr::route(query,translated,jpegr::kHiddenStart,true,jpegRoute))
                return AStatus::ok();
        }
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->isStreamCombinationSupported(translated.v3_4,
                [&](HStatus s, bool supported) {
            status = s;
            *out = supported;
        });
        if (explicitHlg && ret.isOk()) {
            const bool backendSupported=status==HStatus::OK && *out;
            const bool fallback=!backendSupported && mAllowHlg &&
                    hlg::property("vendor.camera.pdx217.hlg_framework_test") &&
                    (status==HStatus::OK || status==HStatus::METHOD_NOT_SUPPORTED) &&
                    hlg::verifiedQueryPair(query,mHlgCameraId);
            ALOGI("HLG10 query: camera=%d legacyStatus=%d legacySupported=%d verifiedPair=%d",
                  mHlgCameraId,int(status),int(backendSupported),int(fallback));
            if (fallback) {
                *out=true;
                return AStatus::ok();
            }
        }
        return transport(ret, status);
    }

    AStatus open(const std::shared_ptr<ad::ICameraDeviceCallback>& callback,
                 std::shared_ptr<ad::ICameraDeviceSession>* out) override {
        if (!callback) return fail(ac::Status::ILLEGAL_ARGUMENT);
        float defaultFocal = 0;
        jpegr::Calibration jpegCal;
        still::ZoomGeometry zoomGeometry;
        bool nativeProfile=false,distortionCompat=false;
        int physicalIndex=-1;
        {
            auto info = mBackend->getCameraCharacteristics([&](HStatus s, const auto& metadata) {
                if (s == HStatus::OK) {
                    defaultFocal = still::defaultFocalLength(metadata.data(), metadata.size());
                    zoomGeometry=still::zoomGeometry(metadata.data(),metadata.size());
                    auto m=hlg::readMetadata(metadata.data(),metadata.size());
                    nativeProfile=lens::rearProfile(m.get());
                    if(!mLogicalRear&&gLensTagsReady.load())physicalIndex=lens::physicalIndex(m.get());
                    distortionCompat=lens::distortionProfile(m.get());

                }
            });
            if (!info.isOk()) defaultFocal = 0;
        }
        std::vector<jpegr::Calibration> physicalCal;
        if(jpegr::enabled())(void)readCalibrations(jpegCal,physicalCal);
        const bool ready=gLensTagsReady.load()&&mLogicalRear&&nativeProfile&&zoomGeometry.valid&&lensReady(physicalCal);
        auto bridge = sp<DeviceCallback>::make(callback,distortionCompat);
        sp<hd::V3_2::ICameraDeviceSession> session;
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->open(bridge, [&](HStatus s, const auto& instance) {
            status = s;
            session = instance;
        });
        auto result = transport(ret, status);
        if (!result.isOk()) return result;
        if (!session) return fail(ac::Status::INTERNAL_ERROR);
        auto cast = hd::V3_5::ICameraDeviceSession::castFrom(session);
        if (!cast.isOk()) {
            auto ignored = session->close();
            (void)ignored.isOk();
            return fail(ac::Status::INTERNAL_ERROR);
        }
        sp<hd::V3_5::ICameraDeviceSession> backend = cast;
        if (!backend) {
            auto ignored = session->close();
            (void)ignored.isOk();
            return fail(ac::Status::INTERNAL_ERROR);
        }
        bridge->setup(backend);
        *out = ndk::SharedRefBase::make<CameraSession>(backend, bridge, mAllowHlg, mLogicalRear, defaultFocal,jpegCal,zoomGeometry,std::move(physicalCal),ready,distortionCompat,zoomGeometry.valid?physicalIndex:-1);
        ALOGI("Sony HIDL camera session opened via AIDL");
        return AStatus::ok();
    }

    AStatus openInjectionSession(const std::shared_ptr<ad::ICameraDeviceCallback>&,
                                 std::shared_ptr<ad::ICameraInjectionSession>*) override {
        return fail(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    AStatus setTorchMode(bool on) override {
        return transport(mBackend->setTorchMode(on ? hc::TorchMode::ON : hc::TorchMode::OFF));
    }

    AStatus turnOnTorchWithStrengthLevel(int32_t) override {
        return fail(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    AStatus getTorchStrengthLevel(int32_t*) override {
        return fail(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    binder_status_t dump(int fd, const char**, uint32_t) override {
        auto* handle = native_handle_create(1, 0);
        if (!handle) return STATUS_NO_MEMORY;
        handle->data[0] = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (handle->data[0] < 0) {
            native_handle_delete(handle);
            return STATUS_BAD_VALUE;
        }
        hidl_handle h;
        h.setTo(handle, true);
        auto ret = mBackend->dumpState(h);
        return ret.isOk() ? STATUS_OK : STATUS_UNKNOWN_ERROR;
    }

private:
    static bool lensReady(const std::vector<jpegr::Calibration>& bank) {
        for(float focal:lens::kFocal)if(!jpegr::byFocal(bank,focal))return false;
        return true;
    }
    bool readCalibrations(jpegr::Calibration& base,std::vector<jpegr::Calibration>& physical) {
        base={};physical.clear();
        std::vector<std::string> ids;
        auto info=mBackend->getCameraCharacteristics([&](HStatus status,const auto& metadata) {
            if(status==HStatus::OK) {
                base=jpegr::calibration(metadata);
                if(mLogicalRear)ids=jpegr::physicalIds(metadata);
            }
        });
        if(!info.isOk()||!base.valid)return false;
        for(const auto& id:ids) {
            jpegr::Calibration c;
            // Sony exposes rear physical devices in the public provider list.
            sp<hd::V3_2::ICameraDevice> device;
            auto publicRet=mProvider->getCameraDeviceInterface_V3_x(
                "device@3.5/internal/"+id,[&](HStatus status,const auto& instance) {
                    if(status==HStatus::OK)device=instance;
                });
            if(publicRet.isOk()&&device) {
                auto ret=device->getCameraCharacteristics([&](HStatus status,const auto& metadata) {
                    if(status==HStatus::OK)c=jpegr::calibration(metadata);
                });
                if(!ret.isOk())c={};
            } else {
                auto ret=mBackend->getPhysicalCameraCharacteristics(id,[&](HStatus status,const auto& metadata) {
                    if(status==HStatus::OK)c=jpegr::calibration(metadata);
                });
                if(!ret.isOk())c={};
            }
            if(!c.valid) {
                ALOGW("Lens compat: calibration unavailable id=%s",id.c_str());
                continue;
            }
            c.physicalId=id;
            physical.push_back(c);
            ALOGI("JPEG_R physical calibration: id=%s focal=%g white=%g origin=%d,%d",
                  id.c_str(),c.focal,c.sensor.white,c.active[0],c.active[1]);
        }
        if(const auto* main=jpegr::byFocal(physical,base.focal))base.physicalId=main->physicalId;
        return true;
    }

    const sp<hd::V3_5::ICameraDevice> mBackend;
    const sp<hp::V2_6::ICameraProvider> mProvider;
    const bool mAllowHlg;
    const int32_t mHlgCameraId;
    const bool mLogicalRear;
};

class CameraProvider final : public ap::BnCameraProvider {
public:
    explicit CameraProvider(sp<hp::V2_6::ICameraProvider> backend)
        : mBackend(std::move(backend)), mNames(std::make_shared<NameRegistry>()) {}

    AStatus setCallback(const std::shared_ptr<ap::ICameraProviderCallback>& callback) override {
        if (!callback) return fail(ac::Status::ILLEGAL_ARGUMENT);
        auto bridge = sp<ProviderCallback>::make(callback, mNames);
        return transport(mBackend->setCallback(bridge));
    }

    AStatus getVendorTags(std::vector<ac::VendorTagSection>* out) override {
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->getVendorTags([&](HStatus s, const auto& sections) {
            status = s;
            if (s != HStatus::OK) return;
            out->resize(sections.size());
            for (size_t i = 0; i < sections.size(); ++i) {
                auto& dst = (*out)[i];
                const auto& src = sections[i];
                dst.sectionName = src.sectionName.c_str();
                dst.tags.resize(src.tags.size());
                for (size_t j = 0; j < src.tags.size(); ++j) {
                    dst.tags[j].tagId = static_cast<int32_t>(src.tags[j].tagId);
                    dst.tags[j].tagName = src.tags[j].tagName.c_str();
                    dst.tags[j].tagType = static_cast<ac::CameraMetadataType>(src.tags[j].tagType);
                }
            }
            for(uint32_t id:{lens::kOptical,lens::kBokeh}) {
                const auto* spec=hlg::compatVendorTag(id);
                bool found=false;
                for(const auto& section:*out)for(const auto& tag:section.tags) {
                    const bool sameId=uint32_t(tag.tagId)==id;
                    const bool sameName=section.sectionName==spec->section&&tag.tagName==spec->name;
                    if(sameId||sameName) {
                        if(!sameId||!sameName||int(tag.tagType)!=spec->type) {
                            ALOGE("Lens compat: vendor tag collision id=0x%x",id);
                            gLensTagsReady.store(false);
                            return;
                        }
                        found=true;
                    }
                }
                if(found)continue;
                auto section=std::find_if(out->begin(),out->end(),[&](const auto& entry) {
                    return entry.sectionName==spec->section;
                });
                if(section==out->end()) {
                    out->emplace_back();
                    section=out->end()-1;
                    section->sectionName=spec->section;
                }
                auto& tag=section->tags.emplace_back();
                tag.tagId=static_cast<int32_t>(id);
                tag.tagName=spec->name;
                tag.tagType=static_cast<ac::CameraMetadataType>(spec->type);
            }
            gLensTagsReady.store(true);
        });
        return transport(ret, status);
    }

    AStatus getCameraIdList(std::vector<std::string>* out) override {
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->getCameraIdList([&](HStatus s, const auto& names) {
            status = s;
            if (s != HStatus::OK) return;
            out->clear();
            for (const auto& name : names) {
                if (std::string(name.c_str()).compare(0, 11, "device@3.5/") != 0) {
                    ALOGE("Unexpected Sony camera version: %s", name.c_str());
                    status = HStatus::INTERNAL_ERROR;
                    out->clear();
                    return;
                }
                out->push_back(mNames->remember(name.c_str()));
            }
        });
        return transport(ret, status);
    }

    AStatus getCameraDeviceInterface(const std::string& name,
                                     std::shared_ptr<ad::ICameraDevice>* out) override {
        auto backendName = mNames->lookup(name);
        if (backendName.empty()) return fail(ac::Status::ILLEGAL_ARGUMENT);
        HStatus status = HStatus::INTERNAL_ERROR;
        sp<hd::V3_2::ICameraDevice> original;
        auto ret = mBackend->getCameraDeviceInterface_V3_x(backendName,
                [&](HStatus s, const auto& device) {
            status = s;
            original = device;
        });
        auto result = transport(ret, status);
        if (!result.isOk()) return result;
        if (!original) return fail(ac::Status::INTERNAL_ERROR);
        auto cast = hd::V3_5::ICameraDevice::castFrom(original);
        if (!cast.isOk()) return fail(ac::Status::INTERNAL_ERROR);
        sp<hd::V3_5::ICameraDevice> device = cast;
        if (!device) return fail(ac::Status::INTERNAL_ERROR);
        bool allowHlg=hlg::cameraAllowed(backendName);
        if (allowHlg && backendName!="device@3.5/internal/2") {
            // Do not expose a backend that has not declared the native Sony profile.
            bool nativeHlg=false;
            auto info=device->getCameraCharacteristics([&](HStatus s,const auto& metadata) {
                if (s==HStatus::OK) nativeHlg=hlg::hasNativeHlg(metadata);
            });
            allowHlg=info.isOk() && nativeHlg;
            ALOGI("HLG10 camera opt-in: %s vendorProfile=%d enabled=%d",
                  backendName.c_str(),int(nativeHlg),int(allowHlg));
        }
        *out = ndk::SharedRefBase::make<CameraDevice>(
                device,allowHlg,allowHlg ? backendName.back()-'0' : -1,
                backendName=="device@3.5/internal/0",mBackend);
        return AStatus::ok();
    }

    AStatus notifyDeviceStateChange(int64_t state) override {
        auto ret = mBackend->notifyDeviceStateChange(static_cast<uint64_t>(state));
        return transport(ret, HStatus::OK);
    }

    AStatus getConcurrentCameraIds(std::vector<ap::ConcurrentCameraIdCombination>* out) override {
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->getConcurrentStreamingCameraIds([&](HStatus s, const auto& groups) {
            status = s;
            if (s != HStatus::OK) return;
            out->resize(groups.size());
            for (size_t i = 0; i < groups.size(); ++i) {
                auto& list = (*out)[i].combination;
                list.clear();
                for (const auto& id : groups[i]) list.emplace_back(id.c_str());
            }
        });
        return transport(ret, status);
    }

    AStatus isConcurrentStreamCombinationSupported(
            const std::vector<ap::CameraIdAndStreamCombination>& configs, bool* out) override {
        hidl_vec<hp::V2_6::CameraIdAndStreamCombination> translated;
        translated.resize(configs.size());
        for (size_t i = 0; i < configs.size(); ++i) {
            hd::V3_5::StreamConfiguration stream;
            if (!toHidlConfig(configs[i].streamConfiguration, stream)) {
                *out = false;
                return AStatus::ok();
            }
            translated[i].cameraId = configs[i].cameraId;
            translated[i].streamConfiguration = std::move(stream.v3_4);
        }
        HStatus status = HStatus::INTERNAL_ERROR;
        auto ret = mBackend->isConcurrentStreamCombinationSupported(translated,
                [&](HStatus s, bool supported) {
            status = s;
            *out = supported;
        });
        return transport(ret, status);
    }

private:
    const sp<hp::V2_6::ICameraProvider> mBackend;
    const std::shared_ptr<NameRegistry> mNames;
};

std::shared_ptr<CameraProvider> gAidlProvider;

}  // namespace

extern "C" __attribute__((visibility("default")))
bool pdx217_register_aidl_provider(hp::V2_6::ICameraProvider* backend, const char* name) {
    if (!backend || !name) return false;
    auto provider = ndk::SharedRefBase::make<CameraProvider>(
            sp<hp::V2_6::ICameraProvider>(backend));
    const std::string instance = std::string(ap::ICameraProvider::descriptor) + "/" + name;
    if (!AServiceManager_isDeclared(instance.c_str())) {
        ALOGE("AIDL service is not declared: %s", instance.c_str());
        return false;
    }
    ABinderProcess_startThreadPool();
    auto status = AServiceManager_addService(provider->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        ALOGE("AIDL registration failed for %s: %d", instance.c_str(), status);
        return false;
    }
    gAidlProvider = std::move(provider);
    ALOGI("Sony camera AIDL bridge registered: %s", instance.c_str());
    return true;
}
}  // namespace pdx217
