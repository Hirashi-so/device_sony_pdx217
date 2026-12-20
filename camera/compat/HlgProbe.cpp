#include "HlgMetadata.h"
#include "SonyStillSession.h"

#include <aidl/android/hardware/camera/provider/ICameraProvider.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceCallback.h>
#include <aidl/android/hardware/camera/device/ICameraDevice.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceSession.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/hardware_buffer.h>
#include <android/hardware/graphics/allocator/4.0/IAllocator.h>
#include <android/hardware/graphics/mapper/4.0/IMapper.h>
#include <vndk/hardware_buffer.h>
#include <cutils/native_handle.h>
#include <fmq/AidlMessageQueue.h>
#include <unistd.h>
#include <poll.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace ad = aidl::android::hardware::camera::device;
namespace ap = aidl::android::hardware::camera::provider;
namespace ah = aidl::android::hardware::common;
using Status = ndk::ScopedAStatus;
using Descriptor = ah::fmq::MQDescriptor<int8_t, ah::fmq::SynchronizedReadWrite>;
using Queue = android::AidlMessageQueue<int8_t, ah::fmq::SynchronizedReadWrite>;
using Buffer = std::unique_ptr<AHardwareBuffer, decltype(&AHardwareBuffer_release)>;
using Clock = std::chrono::steady_clock;
using NativeBuffer=android::hardware::hidl_handle;
namespace gm=android::hardware::graphics::mapper::V4_0;
namespace ga=android::hardware::graphics::allocator::V4_0;

static bool allocateNative(uint32_t width,uint32_t height,uint64_t usage,NativeBuffer& output,uint32_t format=0x7fa30c09) {
    auto mapper=gm::IMapper::getService();
    auto allocator=ga::IAllocator::getService();
    if (!mapper || !allocator) return false;
    gm::IMapper::BufferDescriptorInfo info{};
    info.name="Pdx217HlgEncoderProbe";
    info.width=width;
    info.height=height;
    info.layerCount=1;
    info.format=static_cast<decltype(info.format)>(format);
    info.usage=usage;
    gm::BufferDescriptor descriptor;
    bool created=false,allocated=false;
    auto mr=mapper->createDescriptor(info,[&](gm::Error e,const auto& d) {
        if (e==gm::Error::NONE) { descriptor=d; created=true; }
    });
    if (!mr.isOk() || !created) return false;
    auto ar=allocator->allocate(descriptor,1,[&](gm::Error e,uint32_t,const auto& handles) {
        if (e!=gm::Error::NONE || handles.size()!=1) return;
        const auto* h=handles[0].getNativeHandle();
        if (!h) return;
        auto* clone=native_handle_clone(h);
        if (!clone) return;
        output.setTo(clone,true);
        allocated=true;
    });
    return ar.isOk() && allocated;
}

static bool check(const char* name, const Status& status) {
    printf("%s: %s\n", name, status.getDescription().c_str());
    return status.isOk();
}

class Callback final : public ad::BnCameraDeviceCallback {
public:
    void setup(const Descriptor& desc) {
        queue = std::make_unique<Queue>(desc, false);
        if (!queue->isValid()) queue.reset();
    }

    void setupRing(int slots, int frames, int streams=1) {
        std::lock_guard lock(mutex);
        ringSize = slots;
        totalFrames = frames;
        streamCount = streams;
    }

    Status notify(const std::vector<ad::NotifyMsg>& messages) override {
        std::lock_guard lock(mutex);
        for (const auto& m : messages) {
            if (m.getTag() == ad::NotifyMsg::Tag::error) {
                const auto& e = m.get<ad::NotifyMsg::Tag::error>();
                printf("HAL error frame=%d stream=%d code=%d\n", e.frameNumber,
                       e.errorStreamId, static_cast<int>(e.errorCode));
                failed = true;
            } else if (m.getTag() == ad::NotifyMsg::Tag::shutter) {
                const auto& shutter = m.get<ad::NotifyMsg::Tag::shutter>();
                if (shutter.timestamp > 0)
                    shutterTimes.emplace(shutter.frameNumber, shutter.timestamp);
            }
        }
        cv.notify_all();
        return Status::ok();
    }

    Status processCaptureResult(const std::vector<ad::CaptureResult>& results) override {
        std::lock_guard lock(mutex);
        for (const auto& r : results) {
            inspect(r.frameNumber, r.fmqResultSize, r.result);
            for (const auto& p : r.physicalCameraMetadata)
                inspect(r.frameNumber, p.fmqMetadataSize, p.metadata);
            for (const auto& b : r.outputBuffers) {
                const auto& fence = b.releaseFence;
                bool ready = fence.ints.empty() && fence.fds.empty();
                if (fence.ints.empty() && fence.fds.size() == 1) {
                    pollfd p{fence.fds[0].get(), POLLIN, 0};
                    ready = poll(&p, 1, 2000) == 1 && (p.revents & POLLIN) &&
                            !(p.revents & (POLLERR | POLLHUP | POLLNVAL));
                }
                const bool valid = ringSize > 0 && r.frameNumber >= 0 &&
                        r.frameNumber < totalFrames && ready &&
                        b.status == ad::BufferStatus::OK && b.streamId>=0 &&
                        b.streamId<streamCount &&
                        b.bufferId == int64_t(r.frameNumber % ringSize) + 1;
                if (!valid) failed=true;
                else {
                    const unsigned bit=1u<<b.streamId;
                    auto& mask=seenBuffers[r.frameNumber];
                    if (mask&bit) failed=true;
                    mask|=bit;
                    if (mask==(1u<<streamCount)-1 &&
                        !completed.emplace(r.frameNumber,Clock::now()).second) failed=true;
                }
                if (failed || r.frameNumber < 3 || (r.frameNumber + 1) % 60 == 0 ||
                    r.frameNumber + 1 == totalFrames)
                    printf("Result frame=%d stream=%d id=%lld status=%d fence=%d completed=%zu\n",
                           r.frameNumber,b.streamId,static_cast<long long>(b.bufferId),
                           static_cast<int>(b.status), ready, completed.size());
            }
        }
        cv.notify_all();
        return Status::ok();
    }

    Status requestStreamBuffers(const std::vector<ad::BufferRequest>&,
                                std::vector<ad::StreamBufferRet>* out,
                                ad::BufferRequestStatus* status) override {
        std::lock_guard lock(mutex);
        out->clear();
        *status = ad::BufferRequestStatus::FAILED_UNKNOWN;
        puts("Unexpected HAL buffer management request");
        failed = true;
        cv.notify_all();
        return Status::ok();
    }

    Status returnStreamBuffers(const std::vector<ad::StreamBuffer>&) override {
        std::lock_guard lock(mutex);
        failed = true;
        cv.notify_all();
        return Status::ok();
    }

    bool waitFrame(int32_t frame) {
        std::unique_lock lock(mutex);
        cv.wait_for(lock, std::chrono::seconds(15), [&] {
            return failed || completed.count(frame);
        });
        if (failed || !completed.count(frame)) {
            printf("Buffer reuse blocked: previous frame=%d failed=%d\n",
                   frame, failed);
            return false;
        }
        return true;
    }

    void nativeTest() { std::lock_guard lock(mutex); nativeMode=true; }
    bool waitNative(size_t count) {
        std::unique_lock lock(mutex);
        cv.wait_for(lock,std::chrono::seconds(15),[&] {
            return failed || completed.size()>=count;
        });
        return !failed && completed.size()==count;
    }
    bool reportNative() {
        std::lock_guard lock(mutex);
        double gap=0;
        for(auto it=shutterTimes.begin();it!=shutterTimes.end();++it) {
            auto next=std::next(it);
            if(next!=shutterTimes.end())gap=std::max(gap,(next->second-it->second)/1e6);
        }
        printf("Native summary: configured=%d requested=%d completed=%zu physicalIDs=%zu shutter=%zu maxGapMs=%.2f failed=%d\n",
               int(totalFrames>0),totalFrames,completed.size(),nativeIds.size(),shutterTimes.size(),gap,failed);
        return !failed&&totalFrames>0&&completed.size()==size_t(totalFrames);
    }

    bool wait(size_t count) {
        std::unique_lock lock(mutex);
        cv.wait_for(lock, std::chrono::seconds(15), [&] {
            return failed || (completed.size() >= count && sawHlg);
        });
        printf("Completed buffers: %zu/%zu; Sony HLG result=%d\n",
               completed.size(), count, sawHlg);
        return !failed && completed.size() == count && sawHlg;
    }

    bool report() {
        std::lock_guard lock(mutex);
        const int warmup = totalFrames >= 120 ? 30 : 0;
        std::vector<double> arrival;
        for (const auto& [frame, time] : completed) {
            if (frame >= warmup)
                arrival.push_back(std::chrono::duration<double, std::milli>(
                        time.time_since_epoch()).count());
        }
        std::sort(arrival.begin(), arrival.end());
        printf("Stream summary: requested=%d completed=%zu ring=%d warmup=%d failed=%d "
               "HLG-profile-frames=%zu cinema-usecase-frames=%zu shutter-frames=%zu\n",
               totalFrames, completed.size(), ringSize, warmup, failed,
               profileFrames.size(), usecaseFrames.size(), shutterTimes.size());
        if (arrival.size() > 1 && arrival.back() > arrival.front()) {
            std::vector<double> intervals;
            for (size_t i = 1; i < arrival.size(); ++i)
                intervals.push_back(arrival[i] - arrival[i - 1]);
            std::sort(intervals.begin(), intervals.end());
            const double elapsed = arrival.back() - arrival.front();
            printf("Output arrival fps=%.2f span=%.2f ms interval p50=%.2f "
                   "p95=%.2f max=%.2f ms\n",
                   1000.0 * (arrival.size() - 1) / elapsed, elapsed,
                   intervals[(intervals.size() - 1) / 2],
                   intervals[(intervals.size() - 1) * 95 / 100], intervals.back());
        }
        auto first = shutterTimes.lower_bound(warmup);
        if (first != shutterTimes.end()) {
            auto last = shutterTimes.rbegin();
            if (last->first > first->first && last->second > first->second) {
                const double seconds = (last->second - first->second) / 1e9;
                printf("Shutter timestamp fps=%.2f span=%.3f s frames=%d..%d\n",
                       (last->first - first->first) / seconds, seconds,
                       first->first, last->first);
            }
        }
        return !failed && totalFrames > 0 &&
                completed.size() == static_cast<size_t>(totalFrames) && sawHlg;
    }

private:
    void inspect(int32_t frame, int64_t size, const ad::CameraMetadata& inlineData) {
        std::vector<uint8_t> data;
        if (size) {
            if (size < 0 || size > 16 * 1024 * 1024 || !queue) {
                failed = true;
                return;
            }
            data.resize(static_cast<size_t>(size));
            if (!queue->read(reinterpret_cast<int8_t*>(data.data()), data.size())) {
                failed = true;
                return;
            }
        } else {
            data.assign(inlineData.metadata.begin(), inlineData.metadata.end());
        }
        if (data.empty()) return;
        auto m = pdx217::hlg::readMetadata(data.data(), data.size());
        if (!m) return;
        if(nativeMode) {
            camera_metadata_entry_t id{},crop{},focal{};
            if(!find_camera_metadata_entry(m.get(),ANDROID_LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID,&id)&&
               id.type==TYPE_BYTE&&id.count>1&&id.count<=32&&id.data.u8[id.count-1]==0) {
                std::string physical(reinterpret_cast<const char*>(id.data.u8),id.count-1);
                nativeIds.insert(physical);
                int32_t c[]={-1,-1,-1,-1};
                if(!find_camera_metadata_entry(m.get(),ANDROID_SCALER_CROP_REGION,&crop)&&crop.type==TYPE_INT32&&crop.count==4)
                    std::copy_n(crop.data.i32,4,c);
                const float f=!find_camera_metadata_entry(m.get(),pdx217::hlg::kSonyFocalLength,&focal)&&
                    focal.type==TYPE_FLOAT&&focal.count==1?focal.data.f[0]:-1;
                printf("Native result frame=%d physical=%s focal=%g crop=%d,%d,%d,%d\n",
                       frame,physical.c_str(),f,c[0],c[1],c[2],c[3]);
            }
            return;
        }
        camera_metadata_ro_entry_t e{}, u{};
        if (find_camera_metadata_ro_entry(m.get(), pdx217::hlg::kCinemaProfile, &e) == 0 &&
            e.type == TYPE_BYTE && e.count == 1) {
            if (!sawHlg) printf("Sony result frame=%d cinemaProfile=%u\n",
                                frame, unsigned(e.data.u8[0]));
            if (e.data.u8[0] == 9) profileFrames.insert(frame);
        }
        if (find_camera_metadata_ro_entry(m.get(), pdx217::hlg::kUsecase, &u) == 0 &&
            u.type == TYPE_BYTE && u.count == 1) {
            if (!sawHlg) printf("Sony result frame=%d usecase=%u\n",
                                frame, unsigned(u.data.u8[0]));
            if (u.data.u8[0] == 2) usecaseFrames.insert(frame);
        }
        sawHlg |= profileFrames.count(frame) && usecaseFrames.count(frame);
    }
    std::unique_ptr<Queue> queue;
    std::mutex mutex;
    std::condition_variable cv;
    std::map<int32_t, Clock::time_point> completed;
    std::map<int32_t, int64_t> shutterTimes;
    std::set<int32_t> profileFrames, usecaseFrames;
    std::map<int32_t,unsigned> seenBuffers;
    int ringSize = 0, totalFrames = 0, streamCount=1;
    bool failed = false;
    bool sawHlg = false;
    bool nativeMode = false;
    std::set<std::string> nativeIds;
};

static bool inspectBuffer(AHardwareBuffer* buffer, uint32_t width, uint32_t height) {
    AHardwareBuffer_Planes planes{};
    if (AHardwareBuffer_lockPlanes(buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,
                                  -1, nullptr, &planes)) return false;
    bool good = planes.planeCount == 3;
    uint64_t low = 0, nonzero = 0, invalid = 0, count = 0;
    unsigned minY = 1023, maxY = 0;
    for (unsigned i = 0; good && i < 3; ++i) {
        const auto& p = planes.planes[i];
        const uint32_t w = i ? width/2 : width;
        const uint32_t h = i ? height/2 : height;
        if (!p.data || p.pixelStride < 2 || uint64_t(w-1)*p.pixelStride+2 > p.rowStride) {
            good = false;
            break;
        }
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                uint16_t v;
                memcpy(&v, static_cast<const uint8_t*>(p.data) + size_t(y)*p.rowStride +
                       size_t(x)*p.pixelStride, sizeof(v));
                invalid += (v & 63) != 0;
                v >>= 6;
                ++count;
                low += (v & 3) != 0;
                nonzero += v != 0;
                if (!i) {
                    minY = std::min(minY, unsigned(v));
                    maxY = std::max(maxY, unsigned(v));
                }
            }
        }
    }
    if (AHardwareBuffer_unlock(buffer, nullptr)) good = false;
    printf("P010 samples=%llu low2=%llu nonzero=%llu invalidPadding=%llu Y=%u..%u\n",
           (unsigned long long)count, (unsigned long long)low,
           (unsigned long long)nonzero, (unsigned long long)invalid, minY, maxY);
    return good && count == uint64_t(width)*height*3/2 && nonzero && low && !invalid;
}

static int run(const std::shared_ptr<ad::ICameraDeviceSession>& session,
               const std::shared_ptr<Callback>& cb, int width, int height,
               bool privateFormat, int total, std::vector<Buffer>& buffers,
               int pairMode,std::vector<NativeBuffer>& nativeBuffers) {
    Descriptor descriptor{};
    if (!check("Result queue", session->getCaptureResultMetadataQueue(&descriptor))) return 1;
    cb->setup(descriptor);
    ad::CameraMetadata settings{};
    if (!check("Default settings", session->constructDefaultRequestSettings(
            static_cast<ad::RequestTemplate>(1), &settings))) return 1;

    // Remove inherited Sony mode tags so the bridge must supply them.
    auto defaults = pdx217::hlg::readMetadata(settings.metadata.data(), settings.metadata.size());
    if (!defaults) return 1;
    for (uint32_t tag : {pdx217::hlg::kCinemaProfile, pdx217::hlg::kUsecase}) {
        camera_metadata_entry_t entry{};
        if (find_camera_metadata_entry(defaults.get(), tag, &entry) == 0 &&
            delete_camera_metadata_entry(defaults.get(), entry.index) != 0) return 1;
    }
    settings.metadata.resize(get_camera_metadata_size(defaults.get()));
    memcpy(settings.metadata.data(), defaults.get(), settings.metadata.size());

    // Only the standard output configuration is provided by this client.
    ad::StreamConfiguration config{};
    config.streamConfigCounter = 1;
    config.operationMode = static_cast<decltype(config.operationMode)>(0);
    config.streams.resize(pairMode ? 2 : 1);
    auto& stream = config.streams[0];
    stream.id = 0;
    stream.streamType = static_cast<decltype(stream.streamType)>(0);
    const int previewWidth=pairMode && width==3840 ? (height==1644?2520:1920) : width;
    const int previewHeight=pairMode ? 1080 : height;
    stream.width = previewWidth;
    stream.height = previewHeight;
    stream.format = static_cast<decltype(stream.format)>(privateFormat ? 0x22 : 0x36);
    stream.dataSpace = static_cast<decltype(stream.dataSpace)>(0x12060000);
    const uint64_t usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
                           (privateFormat ? AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE : 0);
    stream.usage = static_cast<decltype(stream.usage)>(usage);
    stream.dynamicRangeProfile = static_cast<decltype(stream.dynamicRangeProfile)>(2);
    stream.groupId = -1;
    stream.sensorPixelModesUsed = {static_cast<decltype(stream.sensorPixelModesUsed)::value_type>(0)};
    stream.useCase = static_cast<decltype(stream.useCase)>(0);

    const uint64_t encoderUsage=0x10000 | (pairMode==2 ? AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN : 0);
    if (pairMode) {
        auto& e=config.streams[1];
        e=stream;
        e.id=1;
        e.width=width;
        e.height=height;
        e.format=static_cast<decltype(e.format)>(pairMode==1 ? 0x22 : 0x36);
        e.usage=static_cast<decltype(e.usage)>(encoderUsage);
    }
    std::vector<ad::HalStream> hal;
    if (!check("Configure HLG10", session->configureStreams(config, &hal)) ||
        hal.size()!=config.streams.size())
        return 1;
    const auto& h = hal[0];
    printf("Returned format=0x%x dataspace=0x%x producer=0x%llx maxBuffers=%d\n",
           unsigned(h.overrideFormat), unsigned(h.overrideDataSpace),
           (unsigned long long)h.producerUsage, h.maxBuffers);
    if (h.id != 0 || unsigned(h.overrideFormat) != 0x36 ||
        unsigned(h.overrideDataSpace) != 0x12060000 || h.maxBuffers < 1 || h.maxBuffers > 16)
        return 1;

    int count=std::min(total,std::min(8,h.maxBuffers));
    if (pairMode) {
        const auto& e=hal[1];
        printf("Encoder returned id=%d format=0x%x dataspace=0x%x producer=0x%llx max=%d\n",
               e.id,unsigned(e.overrideFormat),unsigned(e.overrideDataSpace),
               static_cast<unsigned long long>(e.producerUsage),e.maxBuffers);
        if (e.id!=1 || unsigned(e.overrideFormat)!=(pairMode==1?0x7fa30c09u:0x36u) ||
            unsigned(e.overrideDataSpace)!=0x12060000 || e.maxBuffers<1 || e.maxBuffers>16)
            return 1;
        count=std::min(count,e.maxBuffers);
    }
    cb->setupRing(count,total,pairMode?2:1);
    buffers.reserve(pairMode==2?2*count:count);
    for (int i = 0; i < count; ++i) {
        AHardwareBuffer_Desc desc{};
        desc.width=previewWidth;
        desc.height=previewHeight;
        desc.layers = 1;
        desc.format = 0x36;
        desc.usage = usage | static_cast<uint64_t>(h.producerUsage);
        AHardwareBuffer* b = nullptr;
        const int alloc=AHardwareBuffer_allocate(&desc,&b);
        if (alloc || !b) {
            printf("P010 allocation failed slot=%d size=%dx%d status=%d\n",
                   i,width,height,alloc);
            return 1;
        }
        buffers.emplace_back(b, AHardwareBuffer_release);
    }
    if (pairMode==1) {
        nativeBuffers.resize(count);
        for (int i=0;i<count;++i)
            if (!allocateNative(width,height,encoderUsage|uint64_t(hal[1].producerUsage),nativeBuffers[i])) {
                printf("Native encoder allocation failed slot=%d\n",i);
                return 1;
            }
    } else if (pairMode==2) {
        for (int i=0;i<count;++i) {
            AHardwareBuffer_Desc d{};
            d.width=width; d.height=height; d.layers=1; d.format=0x36;
            d.usage=encoderUsage|uint64_t(hal[1].producerUsage);
            AHardwareBuffer* b=nullptr;
            if (AHardwareBuffer_allocate(&d,&b) || !b) {
                printf("P010 encoder allocation failed slot=%d\n",i);
                return 1;
            }
            buffers.emplace_back(b,AHardwareBuffer_release);
        }
    }
    for (int i = 0; i < total; ++i) {
        const int slot = i % count;
        // Reuse a buffer only after its previous result and release fence.
        if (i >= count && !cb->waitFrame(i - count)) return 1;
        std::vector<ad::CaptureRequest> req(1);
        auto& r = req[0];
        r.frameNumber = i;
        r.inputBuffer.streamId = -1;
        r.settings = settings;
        r.outputBuffers.resize(pairMode?2:1);
        for (size_t j=0;j<r.outputBuffers.size();++j) {
            auto& dst=r.outputBuffers[j];
            dst.streamId=static_cast<int32_t>(j);
            dst.bufferId=slot+1;
            dst.status=ad::BufferStatus::OK;
            // Send each stream's handle on the first use of its buffer ID.
            if (i<count) {
                const native_handle_t* handle=j==0 ?
                        AHardwareBuffer_getNativeHandle(buffers[slot].get()) :
                        pairMode==1 ? nativeBuffers[slot].getNativeHandle() :
                        AHardwareBuffer_getNativeHandle(buffers[count+slot].get());
                if (!handle) return 1;
                for (int k=0;k<handle->numFds;++k) {
                    const int fd=dup(handle->data[k]);
                    if (fd<0) return 1;
                    dst.buffer.fds.emplace_back(fd);
                }
                dst.buffer.ints.assign(handle->data+handle->numFds,
                                       handle->data+handle->numFds+handle->numInts);
            }
        }
        int32_t processed = 0;
        auto status = session->processCaptureRequest(req, {}, &processed);
        if (!status.isOk() || processed != 1) {
            printf("Capture failed frame=%d processed=%d status=%s\n",
                   i, processed, status.getDescription().c_str());
            return 1;
        }
    }

    if (!cb->wait(total)) return 1;
    bool ok = true;
    for (size_t i = 0; i < buffers.size(); ++i) {
        printf("Final buffer slot=%zu ", i);
        const bool record=pairMode==2 && i>=static_cast<size_t>(count);
        ok=inspectBuffer(buffers[i].get(),record?width:previewWidth,
                         record?height:previewHeight) && ok;
    }
    return ok ? 0 : 1;
}

struct ProbeArgs {
    int width=1920,height=1080,total=8,camera=2;
    bool privateFormat=false,listOnly=false;
    int pairMode=0;
};

static bool boundedInt(const char* arg,int minimum,int maximum,int& value) {
    char* end=nullptr;
    const long n=strtol(arg,&end,10);
    if (end==arg || *end || n<minimum || n>maximum) return false;
    value=static_cast<int>(n);
    return true;
}

static bool parseProbeArgs(int argc,char** argv,ProbeArgs& args) {
    if (argc>=2 && std::string(argv[1])=="--list") {
        args.listOnly=true;
        return argc==2 || (argc==3 && boundedInt(argv[2],0,4,args.camera));
    }
    if (argc>6 || (argc>1 && !boundedInt(argv[1],1,4096,args.width)))
        return false;
    if (argc>2) {
        const std::string format=argv[2];
        args.privateFormat=format=="private";
        if (format=="pair-native") args.pairMode=1;
        else if (format=="pair-p010") args.pairMode=2;
        else if (format!="p010" && !args.privateFormat) return false;
    }
    if (argc>3 && !boundedInt(argv[3],1,3600,args.total)) return false;
    args.height=args.width==3840 ? 2160 : 1080;
    if (argc>4 && !boundedInt(argv[4],1,2160,args.height)) return false;
    if (argc>5 && !boundedInt(argv[5],0,4,args.camera)) return false;
    return (args.height==1080 && (args.width==1920 || args.width==2520)) ||
           (args.width==3840 && (args.height==2160 || args.height==1644));
}

static int listStreamSizes(const std::shared_ptr<ad::ICameraDevice>& device) {
    ad::CameraMetadata raw{};
    if (!check("Camera characteristics",device->getCameraCharacteristics(&raw))) return 1;
    auto metadata=pdx217::hlg::readMetadata(raw.metadata.data(),raw.metadata.size());
    if (!metadata) {
        puts("Invalid camera characteristics");
        return 1;
    }
    camera_metadata_entry_t configs{},durations{};
    if (find_camera_metadata_entry(metadata.get(),ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                   &configs)!=0 ||
        configs.type!=TYPE_INT32 || configs.count%4) {
        puts("No valid stream configuration table");
        return 1;
    }
    const bool haveDurations=
            find_camera_metadata_entry(metadata.get(),ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                                       &durations)==0 &&
            durations.type==TYPE_INT64 && durations.count%4==0;
    puts("Original HAL output configurations (not proof of HLG support):");
    for (size_t i=0;i<configs.count;i+=4) {
        const int32_t* p=configs.data.i32+i;
        if (p[3]!=0 || p[1]<1920 ||
            (p[0]!=0x22 && p[0]!=0x23 && p[0]!=0x36 && p[0]!=0x7fa30c09)) continue;
        long long minNs=-1;
        if (haveDurations) {
            for (size_t j=0;j<durations.count;j+=4) {
                const int64_t* d=durations.data.i64+j;
                if (d[0]==p[0] && d[1]==p[1] && d[2]==p[2]) {
                    minNs=static_cast<long long>(d[3]);
                    break;
                }
            }
        }
        printf("format=0x%x size=%dx%d minFrameDurationNs=%lld\n",
               unsigned(p[0]),p[1],p[2],minNs);
    }
    return 0;
}

static int runStillConfig(const std::shared_ptr<ad::ICameraDevice>& device,
                          const std::shared_ptr<ad::ICameraDeviceSession>& session,
                          int camera, const std::string& mode) {
    namespace hlg = pdx217::hlg;
    ad::CameraMetadata raw{};
    if (!check("Camera characteristics", device->getCameraCharacteristics(&raw))) return 1;
    auto characteristics = hlg::readMetadata(raw.metadata.data(), raw.metadata.size());
    if (!characteristics || !hlg::ensureVendorOps()) return 1;
    camera_metadata_entry_t jpeg{};
    if (find_camera_metadata_entry(characteristics.get(), ANDROID_JPEG_MAX_SIZE, &jpeg) ||
        jpeg.type != TYPE_INT32 || jpeg.count != 1 || jpeg.data.i32[0] <= 0) return 1;
    const int jpegBytes = jpeg.data.i32[0];
    const float focal = pdx217::still::defaultFocalLength(raw.metadata.data(), raw.metadata.size());
    if (focal <= 0) return 1;
    const bool missing = mode == "jpeg-missing";
    const bool nativeP010 = mode == "p010-1080";
    const bool jpegOnly = missing || mode == "jpeg-full";
    const bool withJpeg = mode == "hdr-jpeg";
    const bool cinema = mode == "hdr-cinema";
    const bool full = mode == "jpeg-full" || mode == "hdr-full";
    const bool low = missing || mode == "hdr-640";
    const int width = full ? 4032 : low ? 640 : 1920;
    const int height = full ? 3024 : low ? 480 : 1080;

    hlg::Metadata settings(allocate_camera_metadata(8, 128), free_camera_metadata);
    const uint8_t vague = camera == 0 ? 1 : 0;
    const uint8_t usecase = cinema ? 2 : 1;
    const int32_t fps[] = {cinema ? 30 : 1, 30};
    if (!settings || !hlg::put(settings.get(), hlg::kVagueControl, TYPE_BYTE, &vague, 1) ||
        !hlg::put(settings.get(), hlg::kUsecase, TYPE_BYTE, &usecase, 1) ||
        !hlg::put(settings.get(), ANDROID_CONTROL_AE_TARGET_FPS_RANGE, TYPE_INT32, fps, 2) ||
        (!missing && !hlg::put(settings.get(), hlg::kSonyFocalLength, TYPE_FLOAT, &focal, 1)) ||
        sort_camera_metadata(settings.get())) return 1;
    ad::StreamConfiguration config{};
    config.streamConfigCounter = 1;
    config.sessionParams.metadata.resize(get_camera_metadata_size(settings.get()));
    memcpy(config.sessionParams.metadata.data(), settings.get(), config.sessionParams.metadata.size());
    auto add = [&](int w, int h, uint32_t fmt, uint32_t ds, uint64_t usage, int bufferBytes = 0) {
        ad::Stream s{};
        s.id = static_cast<int32_t>(config.streams.size());
        s.streamType = static_cast<decltype(s.streamType)>(0);
        s.width = w;
        s.height = h;
        s.format = static_cast<decltype(s.format)>(fmt);
        s.dataSpace = static_cast<decltype(s.dataSpace)>(ds);
        s.usage = static_cast<decltype(s.usage)>(usage);
        s.bufferSize = bufferBytes;
        s.dynamicRangeProfile = static_cast<decltype(s.dynamicRangeProfile)>(1);
        s.groupId = -1;
        s.sensorPixelModesUsed = {static_cast<decltype(s.sensorPixelModesUsed)::value_type>(0)};
        s.useCase = static_cast<decltype(s.useCase)>(0);
        config.streams.push_back(std::move(s));
    };
    // Exercise the old HAL directly; STANDARD is intentional for this diagnostic.
    // No Camera2 HDR capabilities or output pixels are inferred from negotiation.
    if (jpegOnly || withJpeg)
        add(width, height, 0x21, 0x101, 3, jpegBytes);
    if (!jpegOnly)
        add(width, height, nativeP010 ? 0x36 : 0x22, 0x12060000, nativeP010 ? 3 : 0x900);
    add(960, 720, 0x23, 0x0, 3);
    add(1920, 1440, 0x22, 0x0, 0x900);
    printf("STILL_CONFIG camera=%d case=%s focal=%g missing=%d usecase=%u\n",
           camera,mode.c_str(),focal,int(missing),unsigned(usecase));
    for (const auto& s:config.streams)
        printf("REQUEST id=%d %dx%d format=0x%x ds=0x%x usage=0x%llx\n",
               s.id,s.width,s.height,unsigned(s.format),unsigned(s.dataSpace),
               static_cast<unsigned long long>(s.usage));
    std::vector<ad::HalStream> hal;
    if (!check("Configure native still topology", session->configureStreams(config, &hal))) return 1;
    if (hal.size() != config.streams.size()) return 1;
    for (const auto& h:hal)
        printf("NATIVE id=%d format=0x%x ds=0x%x producer=0x%llx max=%d\n",
               h.id,unsigned(h.overrideFormat),unsigned(h.overrideDataSpace),
               static_cast<unsigned long long>(h.producerUsage),h.maxBuffers);
    puts("PASS: native configuration only; capture pixels not tested");
    return 0;
}

// The direct AIDL client supplies native vendor controls and never uses a framework zoom ratio.
static int runNativeZoom(const std::shared_ptr<ad::ICameraDevice>& device,
                         const std::shared_ptr<ad::ICameraDeviceSession>& session,
                         const std::shared_ptr<Callback>& cb, uint8_t mode,float focal,
                         std::vector<NativeBuffer>& buffers) {
    namespace hlg=pdx217::hlg;
    Descriptor desc{};
    if(!check("Result queue",session->getCaptureResultMetadataQueue(&desc)))return 1;
    cb->setup(desc);
    cb->nativeTest();
    ad::CameraMetadata defaults{},characteristics{};
    if(!check("Default settings",session->constructDefaultRequestSettings(
        static_cast<ad::RequestTemplate>(1),&defaults))||
       !check("Characteristics",device->getCameraCharacteristics(&characteristics)))return 1;
    auto m=hlg::readMetadata(defaults.metadata.data(),defaults.metadata.size());
    auto chars=hlg::readMetadata(characteristics.metadata.data(),characteristics.metadata.size());
    camera_metadata_entry_t e{};
    if(!m||!chars||!hlg::ensureVendorOps()||
       find_camera_metadata_entry(chars.get(),ANDROID_JPEG_MAX_SIZE,&e)||
       e.type!=TYPE_INT32||e.count!=1||e.data.i32[0]<=0)return 1;
    const int jpegBytes=e.data.i32[0];
    hlg::Metadata settings(allocate_camera_metadata(get_camera_metadata_entry_count(m.get())+8,
                           get_camera_metadata_data_count(m.get())+128),free_camera_metadata);
    const uint8_t one=1;
    const int32_t fps[]={30,30};
    if(!settings||append_camera_metadata(settings.get(),m.get())||
       !hlg::put(settings.get(),hlg::kVagueControl,TYPE_BYTE,&one,1)||
       !hlg::put(settings.get(),hlg::kUsecase,TYPE_BYTE,&one,1)||
       !hlg::put(settings.get(),0x80070000,TYPE_BYTE,&mode,1)||
       !hlg::put(settings.get(),hlg::kSonyFocalLength,TYPE_FLOAT,&focal,1)||
       !hlg::put(settings.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,&focal,1)||
       !hlg::put(settings.get(),ANDROID_CONTROL_AE_TARGET_FPS_RANGE,TYPE_INT32,fps,2))return 1;
    if(!find_camera_metadata_entry(settings.get(),ANDROID_CONTROL_ZOOM_RATIO,&e)&&
       delete_camera_metadata_entry(settings.get(),e.index))return 1;
    auto pack=[&](ad::CameraMetadata& out) {
        if(sort_camera_metadata(settings.get()))return false;
        out.metadata.resize(get_camera_metadata_size(settings.get()));
        memcpy(out.metadata.data(),settings.get(),out.metadata.size());
        return true;
    };
    ad::StreamConfiguration config{};
    config.streamConfigCounter=1;
    if(!pack(config.sessionParams))return 1;
    auto add=[&](int w,int h,int format,int ds,uint64_t usage,int bytes=0) {
        ad::Stream st{};
        st.id=int32_t(config.streams.size());
        st.width=w;st.height=h;
        st.format=static_cast<decltype(st.format)>(format);
        st.dataSpace=static_cast<decltype(st.dataSpace)>(ds);
        st.usage=static_cast<decltype(st.usage)>(usage);
        st.bufferSize=bytes;
        st.dynamicRangeProfile=static_cast<decltype(st.dynamicRangeProfile)>(1);
        st.groupId=-1;
        st.sensorPixelModesUsed={static_cast<decltype(st.sensorPixelModesUsed)::value_type>(0)};
        config.streams.push_back(std::move(st));
    };
    add(1920,1440,0x22,0x0,0x900);
    add(960,720,0x23,0x8c20000,3);
    add(4032,3024,0x21,0x8c20000,3,jpegBytes);
    printf("Native zoom probe mode=%u focal=%g one configuration\n",unsigned(mode),focal);
    std::vector<ad::HalStream> hal;
    if(!check("Configure native zoom",session->configureStreams(config,&hal))||hal.size()!=3)return 1;
    int slots=8;
    for(int j=0;j<2;++j) {
        if(hal[j].id!=j||hal[j].maxBuffers<1)return 1;
        slots=std::min(slots,hal[j].maxBuffers);
    }
    const std::vector<float> ratios=mode==1?
        std::vector<float>{1.f,1.5f,2.1f,2.4f,3.f,4.8f,6.3f,6.8f,7.5f,4.f,2.f,1.f}:
        std::vector<float>{1.f,2.f,3.f,4.f,1.f};
    constexpr int dwell=45;
    const int total=int(ratios.size())*dwell;
    cb->setupRing(slots,total,2);
    buffers.resize(2*slots);
    for(int j=0;j<2;++j)for(int slot=0;slot<slots;++slot) {
        const auto& st=config.streams[j];
        if(!allocateNative(st.width,st.height,uint64_t(st.usage)|uint64_t(hal[j].producerUsage),
                           buffers[j*slots+slot],uint32_t(hal[j].overrideFormat)))return 1;
    }
    for(int frame=0;frame<total;++frame) {
        if(frame>=slots&&!cb->waitFrame(frame-slots))return 1;
        const float ratio=ratios[frame/dwell];
        const int w=int(4032/ratio)&~1,h=int(3024/ratio)&~1;
        const int32_t crop[]={((4032-w)/2)&~1,((3024-h)/2)&~1,w,h};
        if(!hlg::put(settings.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,crop,4))return 1;
        if(frame%dwell==0)printf("Native request frame=%d ratio=%g crop=%d,%d,%d,%d\n",
                                 frame,ratio,crop[0],crop[1],crop[2],crop[3]);
        std::vector<ad::CaptureRequest> requests(1);
        auto& r=requests[0];
        r.frameNumber=frame;r.inputBuffer.streamId=-1;
        if(!pack(r.settings))return 1;
        r.outputBuffers.resize(2);
        const int slot=frame%slots;
        for(int j=0;j<2;++j) {
            auto& b=r.outputBuffers[j];
            b.streamId=j;b.bufferId=slot+1;b.status=ad::BufferStatus::OK;
            if(frame<slots) {
                const auto* handle=buffers[j*slots+slot].getNativeHandle();
                if(!handle)return 1;
                for(int k=0;k<handle->numFds;++k) {
                    int fd=dup(handle->data[k]);
                    if(fd<0)return 1;
                    b.buffer.fds.emplace_back(fd);
                }
                b.buffer.ints.assign(handle->data+handle->numFds,
                                     handle->data+handle->numFds+handle->numInts);
            }
        }
        int32_t processed=0;
        auto ret=session->processCaptureRequest(requests,{},&processed);
        if(!ret.isOk()||processed!=1) {
            printf("Native request failed frame=%d status=%s\n",frame,ret.getDescription().c_str());
            return 1;
        }
    }
    return cb->waitNative(total)?0:1;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (geteuid() != 0) {
        puts("Root-only development probe");
        return 1;
    }
    ProbeArgs args{};
    const bool stillConfig = argc >= 2 && std::string(argv[1]) == "--still-config";
    const bool nativeZoom=argc>=2&&std::string(argv[1])=="--native-zoom";
    int nativeMode=1,nativeLens=0;
    std::string stillMode;
    if(nativeZoom) {
        args.camera=0;
        if(argc!=4||!boundedInt(argv[2],0,1,nativeMode)||!boundedInt(argv[3],0,2,nativeLens))return 1;
    } else if (stillConfig) {
        if (argc != 4 || !boundedInt(argv[2], 0, 4, args.camera) ||
            (args.camera != 0 && args.camera != 2)) return 1;
        stillMode = argv[3];
        const std::set<std::string> cases{"jpeg-missing","jpeg-full","hdr-640","hdr-1080",
                                         "hdr-full","p010-1080","hdr-jpeg","hdr-cinema"};
        if (!cases.count(stillMode) || (stillMode == "jpeg-missing" && args.camera != 0)) return 1;
    } else if (!parseProbeArgs(argc,argv,args)) {
        puts("Usage: pdx217_hlg_probe [1920|2520|3840] [p010|private|pair-native|pair-p010] [frames=8] [height] [camera=2]");
        puts("       pdx217_hlg_probe --list [camera=2]");
        puts("       pdx217_hlg_probe --native-zoom [0|1] [0=UW|1=wide|2=tele]");
        puts("3840 accepts height 2160 (default) or 1644; 1920/2520 accept only 1080.");
        return 1;
    }
    const int width=args.width,height=args.height,total=args.total;
    const bool privateFormat=args.privateFormat;
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto provider = ap::ICameraProvider::fromBinder(ndk::SpAIBinder(AServiceManager_checkService(
            "android.hardware.camera.provider.ICameraProvider/internal/0")));
    if (!provider) {
        puts("AIDL provider not available");
        return 1;
    }
    std::vector<std::string> names;
    if (!check("Camera list", provider->getCameraIdList(&names))) return 1;
    const std::string name = "device@1.1/internal/" + std::to_string(args.camera);
    if (std::find(names.begin(), names.end(), name) == names.end()) {
        printf("Camera %d not available\n",args.camera);
        return 1;
    }
    std::shared_ptr<ad::ICameraDevice> device;
    if (!check("Camera device", provider->getCameraDeviceInterface(name, &device)) || !device)
        return 1;
    printf("Selected camera=%d\n",args.camera);
    if (args.listOnly) return listStreamSizes(device);
    auto callback = ndk::SharedRefBase::make<Callback>();
    std::shared_ptr<ad::ICameraDeviceSession> session;
    if (!check("Open", device->open(callback, &session)) || !session) return 1;
    if(nativeZoom) {
        const float focals[]={2.67f,6.64f,6.96f};
        std::vector<NativeBuffer> buffers;
        const int rc=runNativeZoom(device,session,callback,uint8_t(nativeMode),focals[nativeLens],buffers);
        const bool flushed=check("Flush",session->flush());
        const bool closed=check("Close",session->close());
        const bool complete=callback->reportNative();
        return rc||!flushed||!closed||!complete?1:0;
    }
    if (stillConfig) {
        const int rc = runStillConfig(device, session, args.camera, stillMode);
        const bool closed = check("Close", session->close());
        return rc || !closed ? 1 : 0;
    }
    printf("Testing HLG10 profile=2 %dx%d requested format=0x%x\n",
           width,height,privateFormat ? 0x22 : 0x36);
    printf("Target frames=%d\n", total);
    // Keep client buffers alive across flush and close, including error paths.
    std::vector<Buffer> buffers;
    std::vector<NativeBuffer> nativeBuffers;
    const int rc=run(session,callback,width,height,privateFormat,total,buffers,args.pairMode,nativeBuffers);
    const bool flushed = check("Flush", session->flush());
    const bool closed = check("Close", session->close());
    const bool complete = callback->report();
    if (!complete) {
        puts("FAIL: HLG10 stream summary");
        return 1;
    }
    puts(!rc && flushed && closed ?
         (args.pairMode ? "PASS: HLG10 paired HAL buffers (not encoded video)" : "PASS: native HLG10 -> P010")
         : "FAIL: HLG10 test");
    return !rc && flushed && closed ? 0 : 1;
}
