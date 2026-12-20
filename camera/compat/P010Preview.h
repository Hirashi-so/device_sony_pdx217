#pragma once

#include "Tp10Converter.h"
#include "HlgRouting.h"
#include "hdr_probe/msm_media_info.h"

#include <aidl/android/hardware/camera/device/BufferCache.h>
#include <aidl/android/hardware/camera/device/HalStream.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <android/hardware/camera/device/3.2/types.h>
#include <android/hardware/graphics/allocator/4.0/IAllocator.h>
#include <android/hardware/graphics/mapper/4.0/IMapper.h>
#include <android/hardware_buffer.h>
#include <vndk/hardware_buffer.h>
#include <cutils/native_handle.h>
#include <linux/dma-buf.h>
#include <log/log.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <poll.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace pdx217::p010preview {
namespace ad = aidl::android::hardware::camera::device;
namespace hd = android::hardware::camera::device::V3_2;
namespace gm = android::hardware::graphics::mapper::V4_0;
namespace ga = android::hardware::graphics::allocator::V4_0;
using android::hardware::hidl_handle;

class StreamBridge {
    static constexpr uint32_t kTp10 = 0x7fa30c09;
    static constexpr uint32_t kP010 = 0x36;
    static constexpr uint32_t kHlg = 0x12060000;
    static constexpr uint64_t kGpuSample = 0x100;
    static constexpr uint64_t kVideoEncoder = 0x10000;
    static constexpr uint64_t kProtected = 0x4000;
    static constexpr uint64_t kCpuWrite = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    static constexpr uint64_t kCameraOutput = 0x20000;
    static constexpr size_t kMaxSlots = 32;

    struct Source {
        hidl_handle handle;
        size_t bytes = 0;
        unsigned directMatches = 0;
    };
    struct Slot {
        uint64_t id = 0;
        std::unique_ptr<Source> source;
        std::shared_ptr<AHardwareBuffer> target;
        bool sent = false;
        bool pending = false;
        bool poisoned = false;
    };
    struct Pending {
        std::shared_ptr<Slot> slot;
        bool first = false;
    };

    static bool fenceReady(const hidl_handle& fence) {
        const auto* f = fence.getNativeHandle();
        if (!f) return true;
        if (f->numFds == 0 && f->numInts == 0) return true;
        if (f->numFds != 1 || f->numInts != 0 || f->data[0] < 0) return false;
        pollfd p{f->data[0], POLLIN, 0};
        const int rc = poll(&p, 1, 1000);
        return rc == 1 && (p.revents & POLLIN) &&
               !(p.revents & (POLLERR | POLLHUP | POLLNVAL));
    }

    static bool privateHandle(const native_handle_t* h, uint32_t fmt,
                              uint32_t w, uint32_t height) {
        if (!h || h->numFds != 2 || h->numInts < 23) return false;
        const int* fields = h->data + h->numFds;
        return static_cast<uint32_t>(fields[0]) == 0x676d736d &&
               static_cast<uint32_t>(fields[6]) == fmt &&
               fields[4] == static_cast<int32_t>(w) &&
               fields[5] == static_cast<int32_t>(height) &&
               fields[13] > 0 && h->data[0] >= 0;
    }

    static uint64_t handleUsage(const native_handle_t* h) {
        const int* fields = h->data + h->numFds;
        return static_cast<uint64_t>(static_cast<uint32_t>(fields[11])) |
               (static_cast<uint64_t>(static_cast<uint32_t>(fields[12])) << 32);
    }

    std::unique_ptr<Source> allocateSource() {
        auto mapper = gm::IMapper::getService();
        auto allocator = ga::IAllocator::getService();
        if (!mapper || !allocator) {
            ALOGE("P010 preview: gralloc4 unavailable");
            return nullptr;
        }
        gm::IMapper::BufferDescriptorInfo info{};
        info.name = "Pdx217Tp10Preview";
        info.width = mWidth;
        info.height = mHeight;
        info.layerCount = 1;
        info.format = static_cast<decltype(info.format)>(kTp10);
        info.usage = mSourceUsage;
        info.reservedSize = 0;
        gm::BufferDescriptor descriptor;
        bool created = false;
        auto mr = mapper->createDescriptor(info, [&](gm::Error e, const auto& d) {
            if (e == gm::Error::NONE) {
                descriptor = d;
                created = true;
            } else {
                ALOGE("P010 preview: mapper descriptor error=%d", static_cast<int>(e));
            }
        });
        if (!mr.isOk() || !created) return nullptr;
        auto source = std::make_unique<Source>();
        bool allocated = false;
        auto ar = allocator->allocate(descriptor, 1, [&](gm::Error e, uint32_t stride,
                                                       const auto& handles) {
            if (e != gm::Error::NONE || handles.size() != 1) {
                ALOGE("P010 preview: allocator error=%d", static_cast<int>(e));
                return;
            }
            const auto* h = handles[0].getNativeHandle();
            if (!privateHandle(h, kTp10, mWidth, mHeight)) {
                ALOGE("P010 preview: unexpected TP10 allocation layout");
                return;
            }
            const int* fields = h->data + h->numFds;
            const auto bytes = static_cast<size_t>(fields[13]);
            struct stat st{};
            if (fstat(h->data[0], &st) != 0) return;
            const off_t actual=st.st_size ? st.st_size : lseek(h->data[0],0,SEEK_END);
            if (actual != static_cast<off_t>(bytes) ||
                bytes != VENUS_BUFFER_SIZE(COLOR_FMT_NV12_BPP10_UBWC, mWidth, mHeight) ||
                (handleUsage(h) & kProtected)) {
                ALOGE("P010 preview: invalid TP10 allocation size=%zu", bytes);
                return;
            }
            if ((mSourceUsage & 0xf)==AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN &&
                (handleUsage(h) & 0xf)!=AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN) {
                ALOGW("P010 preview: TP10 allocation did not retain CPU_READ_OFTEN");
                return;
            }
            auto* clone = native_handle_clone(h);
            if (!clone) return;
            source->handle.setTo(clone, true);
            source->bytes = bytes;
            allocated = true;
            ALOGI("P010 preview: TP10 allocated %ux%u stride=%u bytes=%zu "
                  "usage=0x%llx handleField1=0x%x",
                  mWidth,mHeight,stride,bytes,
                  static_cast<unsigned long long>(handleUsage(h)),
                  static_cast<unsigned>(fields[1]));
        });
        if (!ar.isOk() || !allocated) return nullptr;
        return source;
    }

    std::shared_ptr<AHardwareBuffer> importTarget(const native_handle_t* h) {
        if (!privateHandle(h, kP010, mWidth, mHeight)) {
            const int format = h && h->numInts > 6 && h->numFds >= 0
                    ? h->data[h->numFds + 6] : -1;
            ALOGE("P010 preview: unexpected destination handle format=0x%x",
                  static_cast<unsigned>(format));
            return nullptr;
        }
        const auto usage = handleUsage(h);
        const int* fields = h->data + h->numFds;
        if ((usage & kProtected) || (usage & 0xf0) != kCpuWrite ||
            fields[2] < static_cast<int32_t>(mWidth)) return nullptr;
        AHardwareBuffer_Desc d{};
        d.width = mWidth;
        d.height = mHeight;
        d.layers = 1;
        d.format = kP010;
        d.usage = usage;
        d.stride = static_cast<uint32_t>(fields[2]);
        AHardwareBuffer* out = nullptr;
        const int rc = AHardwareBuffer_createFromHandle(&d, h,
                AHARDWAREBUFFER_CREATE_FROM_HANDLE_METHOD_CLONE, &out);
        if (rc || !out) {
            ALOGE("P010 preview: destination import failed=%d", rc);
            return nullptr;
        }
        ALOGI("P010 preview: P010 target imported stride=%u usage=0x%llx",
              d.stride, static_cast<unsigned long long>(usage));
        return std::shared_ptr<AHardwareBuffer>(out, AHardwareBuffer_release);
    }

    bool writeTarget(AHardwareBuffer* target) {
        if (mPacked.size() != size_t(mWidth)*mHeight*3/2) return false;
        AHardwareBuffer_Planes p{};
        int rc = AHardwareBuffer_lockPlanes(target, kCpuWrite, -1, nullptr, &p);
        if (rc) {
            ALOGE("P010 preview: destination lock failed=%d", rc);
            return false;
        }
        bool good = p.planeCount == 3;
        for (uint32_t i = 0; good && i < 3; ++i) {
            const auto& plane = p.planes[i];
            const uint32_t w = i ? mWidth/2 : mWidth;
            good = plane.data && plane.pixelStride >= 2 &&
                   uint64_t(w-1)*plane.pixelStride+2 <= plane.rowStride;
        }
        if (good && p.planes[1].data == p.planes[2].data) good = false;
        if (good) {
            const auto* base = reinterpret_cast<const uint8_t*>(mPacked.data());
            const auto& y = p.planes[0];
            const auto& u = p.planes[1];
            const auto& v = p.planes[2];
            if (y.pixelStride == 2 && u.pixelStride == 4 && v.pixelStride == 4 &&
                u.rowStride == v.rowStride &&
                reinterpret_cast<uintptr_t>(v.data) == reinterpret_cast<uintptr_t>(u.data)+2 &&
                u.rowStride >= mWidth*2) {
                for (uint32_t r=0;r<mHeight;++r)
                    memcpy(static_cast<uint8_t*>(y.data)+size_t(r)*y.rowStride,
                           base+size_t(r)*mWidth*2,mWidth*2);
                base += size_t(mWidth)*mHeight*2;
                for (uint32_t r=0;r<mHeight/2;++r)
                    memcpy(static_cast<uint8_t*>(u.data)+size_t(r)*u.rowStride,
                           base+size_t(r)*mWidth*2,mWidth*2);
            } else {
                for (uint32_t i=0;i<3;++i) {
                    const auto& plane=p.planes[i];
                    for (uint32_t r=0;r<(i ? mHeight/2 : mHeight);++r)
                        for (uint32_t x=0;x<(i ? mWidth/2 : mWidth);++x) {
                            const size_t index=i ? size_t(mWidth)*mHeight+
                                    size_t(r)*mWidth+2*x+i-1 : size_t(r)*mWidth+x;
                            memcpy(static_cast<uint8_t*>(plane.data)+size_t(r)*plane.rowStride+
                                   size_t(x)*plane.pixelStride,&mPacked[index],2);
                        }
                }
            }
        } else {
            ALOGE("P010 preview: invalid destination plane layout");
        }
        rc=AHardwareBuffer_unlock(target,nullptr);
        if (rc) ALOGE("P010 preview: destination unlock failed=%d",rc);
        return good && rc==0;
    }

    bool convert(Slot& slot) {
        using Clock=std::chrono::steady_clock;
        const auto started=Clock::now();
        auto& source=*slot.source;
        const auto* h=source.handle.getNativeHandle();
        const int fd=h->data[0];
        bool verifyDirect=false;
        if (mTryDirect) {
            const auto flags=static_cast<uint32_t>(h->data[h->numFds+1]);
            const auto result=mConverter.convertDmaBuf(
                    fd,source.bytes,mWidth,mHeight,flags,mPacked);
            if (result==Tp10Converter::DirectResult::FATAL) {
                slot.poisoned=true;
                mFailed=true;
                return false;
            }
            if (result==Tp10Converter::DirectResult::OK) {
                // Compare repeated writes of each ring buffer, then audit periodically.
                verifyDirect=mAudit ? (source.directMatches<3 || (mFrames && mFrames%127==0))
                                    : mFrames==0;
                if (!verifyDirect) {
                    const auto converted=Clock::now();
                    const bool written=writeTarget(slot.target.get());
                    if (written && (mFrames<3 || (mFrames+1)%60==0)) {
                        const double conversion=std::chrono::duration<double,std::milli>(
                                converted-started).count();
                        const double target=std::chrono::duration<double,std::milli>(
                                Clock::now()-converted).count();
                        ALOGI("P010 direct timing: frame=%llu source+convert=%.2fms target=%.2fms",
                              static_cast<unsigned long long>(mFrames+1),conversion,target);
                    }
                    return written;
                }
                mDirectPacked.swap(mPacked);
            } else {
                ALOGW("P010 direct: falling back to staging for this session");
                mTryDirect=false;
            }
        }
        void* data=mmap(nullptr,source.bytes,PROT_READ,MAP_SHARED,fd,0);
        if (data==MAP_FAILED) return false;
        const auto mapped=Clock::now();
        dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        bool ok=ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)==0;
        const auto readable=Clock::now();
        auto finished=readable;
        if (ok) {
            ok=mConverter.convert(data,source.bytes,mWidth,mHeight,mPacked);
            finished=Clock::now();
            sync.flags=DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
            if (ioctl(fd,DMA_BUF_IOCTL_SYNC,&sync)!=0) ok=false;
        }
        const auto synced=Clock::now();
        munmap(data,source.bytes);
        if (ok && verifyDirect) {
            if (mPacked!=mDirectPacked) {
                size_t mismatches=0, first=0;
                if (mPacked.size()==mDirectPacked.size()) {
                    for (size_t i=0;i<mPacked.size();++i) {
                        if (mPacked[i]!=mDirectPacked[i]) {
                            if (!mismatches) first=i;
                            ++mismatches;
                        }
                    }
                    ALOGW("P010 direct mismatch: id=%llu differing=%zu/%zu first=%zu "
                          "staged=%u direct=%u; disabling direct",
                          static_cast<unsigned long long>(slot.id),mismatches,mPacked.size(),
                          first,unsigned(mPacked[first]),unsigned(mDirectPacked[first]));
                } else {
                    ALOGW("P010 direct mismatch: staged=%zu direct=%zu",
                          mPacked.size(),mDirectPacked.size());
                }
                mTryDirect=false;
                mConverter.resetDirect();
            } else {
                if (source.directMatches<3) ++source.directMatches;
                ALOGI("P010 direct match: id=%llu pass=%u/3 samples=%zu frame=%llu",
                      static_cast<unsigned long long>(slot.id),source.directMatches,
                      mPacked.size(),static_cast<unsigned long long>(mFrames+1));
            }
        }
        const auto converted=Clock::now();
        const bool written=ok && writeTarget(slot.target.get());
        if (written && (mFrames<3 || (mFrames+1)%60==0)) {
            const auto conversion=std::chrono::duration<double,std::milli>(
                    converted-started).count();
            const auto target=std::chrono::duration<double,std::milli>(
                    Clock::now()-converted).count();
            ALOGI("P010 timing: frame=%llu source+convert=%.2fms target=%.2fms",
                  static_cast<unsigned long long>(mFrames+1),conversion,target);
            auto ms=[](auto a,auto b) {
                return std::chrono::duration<double,std::milli>(b-a).count();
            };
            ALOGI("P010 source timing: frame=%llu map=%.2fms syncStart=%.2fms "
                  "convert=%.2fms syncEnd=%.2fms unmap=%.2fms",
                  static_cast<unsigned long long>(mFrames+1),ms(started,mapped),
                  ms(mapped,readable),ms(readable,finished),ms(finished,synced),
                  ms(synced,converted));
        }
        return written;
    }

public:
    bool selected(int32_t stream) {
        std::lock_guard lock(mLock);
        return mActive && stream==mStream;
    }

    bool canConfigure(const ad::StreamConfiguration&) {
        std::lock_guard lock(mLock);
        return !mFailed && mPending.empty();
    }

    bool retain(const ad::Stream& in,ad::HalStream& h) {
        std::lock_guard lock(mLock);
        if (!mActive || mFailed || !mPending.empty() || in.id!=mStream || h.id!=mStream ||
            in.width!=static_cast<int32_t>(mWidth) || in.height!=static_cast<int32_t>(mHeight) ||
            static_cast<uint32_t>(h.overrideFormat)!=kTp10 ||
            static_cast<uint32_t>(h.overrideDataSpace)!=kHlg ||
            static_cast<uint64_t>(h.producerUsage)!=mBackendProducerUsage ||
            static_cast<uint64_t>(h.consumerUsage)!=mBackendConsumerUsage ||
            h.maxBuffers!=mBackendMaxBuffers) return false;
        h.overrideFormat=static_cast<decltype(h.overrideFormat)>(kP010);
        h.producerUsage=static_cast<decltype(h.producerUsage)>(kCpuWrite|kCameraOutput);
        ALOGI("P010 preview: retained stream=%d %ux%u slots=%zu",mStream,mWidth,mHeight,mSlots.size());
        return true;
    }

    void configure(const ad::StreamConfiguration& config, std::vector<ad::HalStream>& out,
                   bool explicitHlg = false) {
        std::lock_guard lock(mLock);
        char value[PROP_VALUE_MAX]{};
        if (!explicitHlg &&
            (__system_property_get("vendor.camera.pdx217.capture_tp10",value)<=0 ||
             strcmp(value,"3")!=0)) return;
        for (const auto& in : config.streams) {
            const auto usage=static_cast<uint64_t>(in.usage);
            const auto format=static_cast<uint32_t>(in.format);
            const auto profile=static_cast<int64_t>(in.dynamicRangeProfile);
            const bool eligible=explicitHlg
                    ? profile==2 && (format==0x22 || format==kP010)
                    : profile==1 && format==0x22 && (usage & kGpuSample)!=0;
            if (!eligible || static_cast<int32_t>(in.streamType)!=0 ||
                (usage & kProtected) || (!explicitHlg && (usage & kVideoEncoder)) ||
                in.width<=0 || in.height<=0 || in.width>4096 || in.height>2160 ||
                (in.width & 1) || (in.height & 1)) continue;
            for (auto& h : out) {
                if (h.id!=in.id || static_cast<uint32_t>(h.overrideFormat)!=kTp10 ||
                    static_cast<uint32_t>(h.overrideDataSpace)!=kHlg ||
                    h.maxBuffers<=0 || h.maxBuffers>16) continue;
                mWidth=static_cast<uint32_t>(in.width);
                mHeight=static_cast<uint32_t>(in.height);
                mBackendProducerUsage=static_cast<uint64_t>(h.producerUsage);
                mBackendConsumerUsage=static_cast<uint64_t>(h.consumerUsage);
                mBackendMaxBuffers=h.maxBuffers;
                mSourceUsage=(explicitHlg ? hlg::backendUsage(in) : usage) |
                        static_cast<uint64_t>(h.producerUsage);
                if (mSourceUsage & kProtected) return;
                AHardwareBuffer_Desc test{};
                test.width=mWidth;
                test.height=mHeight;
                test.layers=1;
                test.format=kP010;
                test.usage=usage|kCpuWrite|kCameraOutput;
                AHardwareBuffer* trial=nullptr;
                const int rc=AHardwareBuffer_allocate(&test,&trial);
                if (rc || !trial) {
                    ALOGW("P010 preview: destination allocation rejected=%d; keeping Sony stream",rc);
                    return;
                }
                auto copy=importTarget(AHardwareBuffer_getNativeHandle(trial));
                AHardwareBuffer_release(trial);
                if (!copy) {
                    ALOGW("P010 preview: destination import rejected; keeping Sony stream");
                    return;
                }
                const uint64_t originalUsage=mSourceUsage;
                char cacheMode[PROP_VALUE_MAX]{};
                const bool tryCachedSource=
                        __system_property_get("vendor.camera.pdx217.tp10_cache",cacheMode)>0 &&
                        (!strcmp(cacheMode,"2") || !strcmp(cacheMode,"3"));
                if (tryCachedSource) {
                    mSourceUsage=(mSourceUsage & ~uint64_t(0xf)) |
                            AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
                    ALOGI("P010 preview: requesting TP10 CPU_READ_OFTEN allocation");
                }
                mSpare=allocateSource();
                if (!mSpare && mSourceUsage!=originalUsage) {
                    ALOGW("P010 preview: CPU_READ_OFTEN rejected; retrying original usage");
                    mSourceUsage=originalUsage;
                    mSpare=allocateSource();
                }
                if (!mSpare) {
                    ALOGW("P010 preview: allocation failed, leaving Sony stream unchanged");
                    return;
                }
                mTryDirect=hlg::property("vendor.camera.pdx217.tp10_direct",explicitHlg);
                mAudit=hlg::property("vendor.camera.pdx217.tp10_verify") ||
                       !explicitHlg;
                ALOGI("P010 direct: requested=%d audit=%d stream=%d",mTryDirect,mAudit,in.id);
                mActive=true;
                mStream=in.id;
                h.overrideFormat=static_cast<decltype(h.overrideFormat)>(kP010);
                h.producerUsage=static_cast<decltype(h.producerUsage)>(kCpuWrite|kCameraOutput);
                ALOGI("P010 preview: active stream=%d %ux%u sourceUsage=0x%llx targetUsage=0x%llx",
                      mStream,mWidth,mHeight,static_cast<unsigned long long>(mSourceUsage),
                      static_cast<unsigned long long>(usage|kCpuWrite|kCameraOutput));
                return;
            }
        }
        ALOGI("P010 preview: no eligible HLG GPU stream");
    }

    void forget(const std::vector<ad::BufferCache>& caches) {
        std::lock_guard lock(mLock);
        if (!mActive) return;
        for (const auto& c : caches) {
            if (c.streamId==mStream) mSlots.erase(static_cast<uint64_t>(c.bufferId));
        }
    }

    bool prepare(uint32_t frame, hd::StreamBuffer& out) {
        std::lock_guard lock(mLock);
        if (!mActive || out.streamId!=mStream) return true;
        if (mFailed || !out.bufferId || mPending.count(frame)) return false;
        const uint64_t id=out.bufferId;
        auto it=mSlots.find(id);
        const auto* handle=out.buffer.getNativeHandle();
        if (it==mSlots.end()) {
            if (!handle || mSlots.size()>=kMaxSlots) return false;
            auto slot=std::make_shared<Slot>();
            slot->id=id;
            slot->target=importTarget(handle);
            if (!slot->target) return false;
            slot->source=mSpare ? std::move(mSpare) : allocateSource();
            if (!slot->source) return false;
            it=mSlots.emplace(id,std::move(slot)).first;
        } else if (handle) {
            ALOGE("P010 preview: unexpected repeated destination handle id=%llu",
                  static_cast<unsigned long long>(id));
            return false;
        }
        auto& slot=it->second;
        if (slot->pending || slot->poisoned || !fenceReady(out.acquireFence)) {
            ALOGE("P010 preview: busy buffer or acquire fence failed");
            return false;
        }
        const bool first=!slot->sent;
        if (first) {
            auto* clone=native_handle_clone(slot->source->handle.getNativeHandle());
            if (!clone) return false;
            out.buffer.setTo(clone,true);
        } else {
            out.buffer.setTo(nullptr,false);
        }
        out.acquireFence.setTo(nullptr,false);
        slot->sent=true;
        slot->pending=true;
        mPending.emplace(frame,Pending{slot,first});
        return true;
    }

    void cancel(uint32_t frame, bool uncertain=false) {
        std::lock_guard lock(mLock);
        auto it=mPending.find(frame);
        if (it==mPending.end()) return;
        auto& slot=it->second.slot;
        slot->pending=false;
        if (uncertain) {
            slot->poisoned=true;
            mFailed=true;
        }
        else if (it->second.first) slot->sent=false;
        mPending.erase(it);
    }

    bool finish(uint32_t frame, const hd::StreamBuffer& in, ad::StreamBuffer& out,
                bool& conversionError) {
        std::lock_guard lock(mLock);
        conversionError=false;
        if (!mActive || in.streamId!=mStream) return true;
        auto it=mPending.find(frame);
        if (it==mPending.end() || (in.bufferId && in.bufferId!=it->second.slot->id)) {
            ALOGE("P010 preview: unexpected result frame=%u",frame);
            return false;
        }
        auto slot=it->second.slot;
        mPending.erase(it);
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        const bool ready=fenceReady(in.releaseFence);
        if (!ready) {
            slot->poisoned=true;
            mFailed=true;
        }
        const bool backendOK=in.status==hd::BufferStatus::OK;
        const bool good=backendOK && ready && convert(*slot);
        slot->pending=false;
        out.buffer={};
        out.acquireFence={};
        out.releaseFence={};
        out.bufferId=static_cast<int64_t>(slot->id);
        if (!good) {
            out.status=ad::BufferStatus::ERROR;
            conversionError=backendOK;
            ALOGE("P010 preview: result failed frame=%u backendOK=%d fence=%d",
                  frame,backendOK,ready);
        } else if (++mFrames<=3 || mFrames%60==0) {
            const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now()-start).count();
            ALOGI("P010 preview: converted frame=%u total=%llu elapsed=%lldms",
                  frame,static_cast<unsigned long long>(mFrames),static_cast<long long>(ms));
        }
        return true;
    }

private:
    std::mutex mLock;
    bool mActive=false;
    bool mFailed=false;
    bool mTryDirect=false;
    bool mAudit=false;
    int32_t mStream=-1;
    uint32_t mWidth=0,mHeight=0;
    uint64_t mSourceUsage=0,mFrames=0;
    uint64_t mBackendProducerUsage=0,mBackendConsumerUsage=0;
    int32_t mBackendMaxBuffers=0;
    std::unique_ptr<Source> mSpare;
    std::map<uint64_t,std::shared_ptr<Slot>> mSlots;
    std::map<uint32_t,Pending> mPending;
    Tp10Converter mConverter;
    std::vector<uint16_t> mPacked,mDirectPacked;
};
// Each converted output owns its own ring, converter and frame bookkeeping.
class Bridge {
public:
    bool selected(int32_t stream) {
        std::lock_guard lock(mLock);
        return mStreams.count(stream)!=0;
    }
    bool canConfigure(const ad::StreamConfiguration& config) {
        std::lock_guard lock(mLock);
        for (auto& [id,stream]:mStreams)
            if (!stream->canConfigure(config)) return false;
        return true;
    }
    bool configure(const ad::StreamConfiguration& config,std::vector<ad::HalStream>& out,
                   bool explicitHlg=false) {
        std::lock_guard lock(mLock);
        std::map<int32_t,std::unique_ptr<StreamBridge>> next;
        for (const auto& s:config.streams) {
            if (explicitHlg && hlg::nativeEncoder(s)) continue;
            const auto previous=mStreams.find(s.id);
            if (explicitHlg && previous!=mStreams.end()) {
                auto h=std::find_if(out.begin(),out.end(),[&](const ad::HalStream& stream) {
                    return stream.id==s.id;
                });
                if (h==out.end() || !previous->second->retain(s,*h)) {
                    ALOGE("P010 preview: retained backend stream changed id=%d",s.id);
                    return false;
                }
                continue;
            }
            ad::StreamConfiguration single=config;
            single.streams={s};
            auto bridge=std::make_unique<StreamBridge>();
            bridge->configure(single,out,explicitHlg);
            if (bridge->selected(s.id)) next.emplace(s.id,std::move(bridge));
            else if (explicitHlg) return false;
            // Preserve the original single-output SDR debugging path.
            if (!explicitHlg && !next.empty()) break;
        }
        if (explicitHlg) for (const auto& s:config.streams) {
            auto previous=mStreams.find(s.id);
            if (previous!=mStreams.end() && !hlg::nativeEncoder(s))
                next.emplace(s.id,std::move(previous->second));
        }
        mStreams.swap(next);
        return true;
    }
    void forget(const std::vector<ad::BufferCache>& caches) {
        std::lock_guard lock(mLock);
        for (auto& [id,stream]:mStreams) stream->forget(caches);
    }
    bool prepare(uint32_t frame,hd::StreamBuffer& out) {
        std::lock_guard lock(mLock);
        auto it=mStreams.find(out.streamId);
        return it==mStreams.end() || it->second->prepare(frame,out);
    }
    void cancel(uint32_t frame,bool uncertain=false) {
        std::lock_guard lock(mLock);
        for (auto& [id,stream]:mStreams) stream->cancel(frame,uncertain);
    }
    bool finish(uint32_t frame,const hd::StreamBuffer& in,ad::StreamBuffer& out,bool& error) {
        std::lock_guard lock(mLock);
        auto it=mStreams.find(in.streamId);
        error=false;
        return it==mStreams.end() || it->second->finish(frame,in,out,error);
    }
private:
    std::mutex mLock;
    std::map<int32_t,std::unique_ptr<StreamBridge>> mStreams;
};
} // namespace pdx217::p010preview
