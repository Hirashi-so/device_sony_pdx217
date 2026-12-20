#define LOG_TAG "Pdx217HdrRuntime"

#include "HdrRuntimeProbe.h"
#include "Tp10Converter.h"
#include <android/hardware_buffer.h>
#include <log/log.h>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <memory>
#include <vector>

namespace pdx217 {
namespace {

using Clock = std::chrono::steady_clock;
long long elapsed(Clock::time_point start) {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count());
}

bool saveP010(const std::vector<uint16_t>& pixels, uint32_t w, uint32_t h) {
    char path[160];
    snprintf(path,sizeof(path),"/data/vendor/camera/pdx217-probe/live-%ux%u-runtime.p010",w,h);
    int fd=open(path,O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,0600);
    if (fd<0) {
        ALOGE("P010 runtime output open failed: %d",errno);
        return false;
    }
    const auto* data=reinterpret_cast<const uint8_t*>(pixels.data());
    const size_t bytes=pixels.size()*sizeof(uint16_t);
    size_t done=0;
    while (done<bytes) {
        const auto n=write(fd,data+done,bytes-done);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) break;
        done+=static_cast<size_t>(n);
    }
    const bool ok=close(fd)==0 && done==bytes;
    if (!ok) unlink(path);
    else ALOGI("P010 runtime saved %s bytes=%zu",path,done);
    return ok;
}

bool validPlane(const AHardwareBuffer_Plane& plane,uint32_t w,uint32_t h) {
    if (!plane.data || !w || !h || plane.pixelStride<2) return false;
    return uint64_t(w-1)*plane.pixelStride+2 <= plane.rowStride;
}

bool testGralloc(const std::vector<uint16_t>& packed,uint32_t w,uint32_t h) {
    AHardwareBuffer_Desc desc{};
    desc.width=w; desc.height=h; desc.layers=1;
    desc.format=AHARDWAREBUFFER_FORMAT_YCbCr_P010;
    desc.usage=AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
               AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    AHardwareBuffer* raw=nullptr;
    const int status=AHardwareBuffer_allocate(&desc,&raw);
    if (status || !raw) {
        ALOGE("P010 gralloc allocation failed: %d format=0x%x",status,desc.format);
        return false;
    }
    std::unique_ptr<AHardwareBuffer,decltype(&AHardwareBuffer_release)> buffer(
        raw,AHardwareBuffer_release);
    AHardwareBuffer_Desc actual{};
    AHardwareBuffer_describe(raw,&actual);
    ALOGI("P010 gralloc allocated %ux%u format=0x%x stride=%u usage=0x%llx",
          actual.width,actual.height,actual.format,actual.stride,
          static_cast<unsigned long long>(actual.usage));
    if (actual.format!=desc.format || actual.width!=w || actual.height!=h ||
        actual.layers!=1) {
        ALOGE("P010 gralloc returned an incompatible description");
        return false;
    }

    auto access = [&](bool writing,size_t& mismatches) {
        AHardwareBuffer_Planes planes{};
        const int rc=AHardwareBuffer_lockPlanes(raw,
            writing ? AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN :
                      AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN,-1,nullptr,&planes);
        if (rc) {
            ALOGE("P010 gralloc lockPlanes(%s) failed: %d",writing ? "write" : "read",rc);
            return false;
        }
        bool valid=planes.planeCount==3;
        for (uint32_t i=0;valid && i<3;++i)
            valid=validPlane(planes.planes[i],i ? w/2 : w,i ? h/2 : h);
        if (valid) {
            if (planes.planes[1].data==planes.planes[2].data) valid=false;
        }
        if (valid) {
            for (uint32_t i=0;i<3;++i) {
                const auto& plane=planes.planes[i];
                ALOGI("P010 gralloc %s plane=%u row=%u pixel=%u",writing ? "write" : "read",
                      i,plane.rowStride,plane.pixelStride);
                const uint32_t pw=i ? w/2 : w, ph=i ? h/2 : h;
                for (uint32_t y=0;y<ph;++y) {
                    auto* row=static_cast<uint8_t*>(plane.data)+size_t(y)*plane.rowStride;
                    for (uint32_t x=0;x<pw;++x) {
                        const size_t index=i ? size_t(w)*h+size_t(y)*w+2*x+(i-1) :
                                               size_t(y)*w+x;
                        auto* address=row+size_t(x)*plane.pixelStride;
                        if (writing) {
                            memcpy(address,&packed[index],sizeof(uint16_t));
                        } else {
                            uint16_t value=0;
                            memcpy(&value,address,sizeof(value));
                            mismatches+=value!=packed[index];
                        }
                    }
                }
            }
        } else {
            ALOGE("P010 gralloc invalid plane layout count=%u",planes.planeCount);
        }
        const int unlocked=AHardwareBuffer_unlock(raw,nullptr);
        if (unlocked) ALOGE("P010 gralloc unlock failed: %d",unlocked);
        return valid && unlocked==0;
    };

    size_t mismatches=0;
    if (!access(true,mismatches) || !access(false,mismatches)) return false;
    ALOGI("P010 gralloc roundtrip mismatches=%zu/%zu",mismatches,packed.size());
    return mismatches==0;
}

} // namespace

void runHdrRuntimeProbe(const void* pixels,size_t bytes,uint32_t width,uint32_t height) {
    ALOGI("TP10 runtime worker started: %ux%u bytes=%zu",width,height,bytes);
    Tp10Converter converter;
    std::vector<uint16_t> first,second;
    auto start=Clock::now();
    if (!converter.convert(pixels,bytes,width,height,first)) {
        ALOGE("TP10 runtime conversion failed");
        return;
    }
    ALOGI("TP10 cold conversion: %lld ms",elapsed(start));
    start=Clock::now();
    if (!converter.convert(pixels,bytes,width,height,second)) {
        ALOGE("TP10 warm conversion failed");
        return;
    }
    const auto ms=elapsed(start);
    size_t mismatches=0, padding=0;
    if (first.size()!=second.size()) {
        ALOGE("TP10 output size changed");
        return;
    }
    for (size_t i=0;i<first.size();++i) {
        mismatches+=first[i]!=second[i];
        padding+=(first[i]&63)!=0;
    }
    ALOGI("TP10 warm conversion: %lld ms mismatches=%zu/%zu invalidPadding=%zu",
          ms,mismatches,first.size(),padding);
    if (mismatches || padding) return;
    const bool saved=saveP010(first,width,height);
    const bool gralloc=testGralloc(first,width,height);
    ALOGI("P010 runtime result: packed=%s gralloc=%s",saved ? "PASS" : "FAIL",
          gralloc ? "PASS" : "FAIL");
}

} // namespace pdx217
