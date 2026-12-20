#define LOG_TAG "Pdx217HdrRuntime"

#include "Tp10Converter.h"
#include "hdr_probe/msm_media_info.h"
#include <log/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <linux/dma-buf.h>
#include <cstring>
#include <cerrno>
#include <algorithm>
#include <chrono>
#include <new>
#include <sys/system_properties.h>

namespace pdx217 {
namespace {

using I = int32_t;
using U = uint32_t;
using F = uint64_t;
using M = void*;

struct Format { U order, type; };
struct Desc {
    U type;
    size_t w, h, d, a, row, slice;
    U mip, samples;
    M parent;
};
struct IonPtr { U type, cache; int fd; void* ptr; };

struct Heap { char name[32]; U type, id, reserved[3]; };
struct Query { U count, reserved; uint64_t heaps; U padding[2]; };
struct Alloc { uint64_t len; U mask, flags, fd, unused; };

constexpr F RO = 4, RW = 1, EXT = 1ULL << 29, HOST = 8;
constexpr size_t kMaxCompressed = 64 * 1024 * 1024;
constexpr size_t kMaxOutput = 128 * 1024 * 1024;
constexpr F kQueueProfiling = 2;
using Clock = std::chrono::steady_clock;

double wallMs(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

struct Timing {
    double wall = 0, y = -1, uv = -1, read = -1;
};

struct CopyTiming {
    double begin = 0, copy = 0, pad = 0, end = 0;
};

bool requestCachedStaging() {
    char value[PROP_VALUE_MAX]{};
    return __system_property_get("vendor.camera.pdx217.tp10_cache",value)>0 &&
           (!strcmp(value,"1") || !strcmp(value,"3"));
}

const char* kSource = R"CLC(
const sampler_t s = CLK_NORMALIZED_COORDS_FALSE |
    CLK_ADDRESS_CLAMP_TO_EDGE | CLK_FILTER_NEAREST;

__kernel void readY(read_only image2d_t src, __global ushort* dst) {
    uint x = get_global_id(0), y = get_global_id(1);
    dst[y * get_global_size(0) + x] =
        convert_ushort_sat_rte(read_imagef(src,s,(int2)(x,y)).x * 1023.0f) << 6;
}

__kernel void readUV(read_only image2d_t src, __global ushort* dst) {
    uint x = get_global_id(0), y = get_global_id(1);
    uint width = 2 * get_global_size(0), height = 2 * get_global_size(1);
    uint i = width * height + y * width + 2*x;
    float2 p = read_imagef(src,s,(int2)(x,y)).xy;
    dst[i] = convert_ushort_sat_rte(p.x*1023.0f) << 6;
    dst[i+1] = convert_ushort_sat_rte(p.y*1023.0f) << 6;
}
)CLC";

const char* kVectorSource = R"CLC(
#pragma OPENCL EXTENSION cl_qcom_vector_image_ops : enable
const sampler_t s = CLK_NORMALIZED_COORDS_FALSE |
    CLK_ADDRESS_CLAMP_TO_EDGE | CLK_FILTER_NEAREST;

inline ushort4 pack10(float4 p) {
    return convert_ushort4_sat_rte(p * 1023.0f) << (ushort4)(6);
}

__kernel void readY4(read_only image2d_t src, __global ushort* dst) {
    uint x = 4 * get_global_id(0), y = get_global_id(1);
    uint width = 4 * get_global_size(0);
    float4 p = qcom_read_imagef_4x1(src, s, (float2)(x,y) + 0.5f, 0);
    vstore4(pack10(p), 0, dst + y * width + x);
}

__kernel void readUV4(read_only image2d_t src, __global ushort* dst) {
    uint x = 2 * get_global_id(0), y = 2 * get_global_id(1);
    uint width = 4 * get_global_size(0), height = 4 * get_global_size(1);
    float2 coord = (float2)(x,y) + 0.5f;
    float4 u = qcom_read_imagef_2x2(src, s, coord, 0);
    float4 v = qcom_read_imagef_2x2(src, s, coord, 1);
    uint offset = width * height + y * width + 2 * x;
    // The vector read orders the top pair last and in reverse order.
    vstore4(pack10((float4)(u.s3,v.s3,u.s2,v.s2)), 0, dst + offset);
    vstore4(pack10((float4)(u.s0,v.s0,u.s1,v.s1)), 0, dst + offset + width);
}
)CLC";

bool check(const char* what, I rc) {
    if (!rc) return true;
    ALOGE("TP10 OpenCL %s failed: %d", what, rc);
    return false;
}

U ionMask(int ion) {
    Heap heaps[32]{};
    Query q{};
    q.count = 32;
    q.heaps = reinterpret_cast<uintptr_t>(heaps);
    if (ioctl(ion, _IOWR('I', 8, Query), &q)) {
        ALOGE("ION_QUERY failed: %d", errno);
        return 0;
    }
    for (U i = 0; i < std::min(q.count, 32U); ++i) {
        heaps[i].name[31] = '\0';
        if (heaps[i].type == 0 && heaps[i].id < 32 &&
            strstr(heaps[i].name, "system") && !strstr(heaps[i].name, "secure"))
            return 1U << heaps[i].id;
    }
    return 0;
}

bool syncBuffer(int fd, uint64_t flags) {
    dma_buf_sync sync{flags};
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) == 0) return true;
    ALOGE("TP10 staging DMA sync failed: %d", errno);
    return false;
}

} // namespace

struct Tp10Converter::Impl {
    M lib = nullptr;
#define CL_DECL(name, ret, ...) ret (*name)(__VA_ARGS__) = nullptr
    CL_DECL(clGetPlatformIDs, I, U,M*,U*);
    CL_DECL(clGetDeviceIDs, I, M,F,U,M*,U*);
    CL_DECL(clGetDeviceInfo, I, M,U,size_t,void*,size_t*);
    CL_DECL(clGetEventProfilingInfo, I, M,U,size_t,void*,size_t*);
    CL_DECL(clReleaseEvent, I, M);
    CL_DECL(clCreateContext, M, const intptr_t*,U,const M*,
            void(*)(const char*,const void*,size_t,void*),void*,I*);
    CL_DECL(clCreateCommandQueue, M, M,M,F,I*);
    CL_DECL(clCreateImage, M, M,F,const Format*,const Desc*,void*,I*);
    CL_DECL(clCreateBuffer, M, M,F,size_t,void*,I*);
    CL_DECL(clCreateProgramWithSource, M, M,U,const char**,const size_t*,I*);
    CL_DECL(clBuildProgram, I, M,U,const M*,const char*,void(*)(M,void*),void*);
    CL_DECL(clGetProgramBuildInfo, I, M,M,U,size_t,void*,size_t*);
    CL_DECL(clCreateKernel, M, M,const char*,I*);
    CL_DECL(clSetKernelArg, I, M,U,size_t,const void*);
    CL_DECL(clEnqueueNDRangeKernel, I, M,M,U,const size_t*,const size_t*,
            const size_t*,U,const M*,M*);
    CL_DECL(clEnqueueReadBuffer, I, M,M,U,size_t,size_t,void*,U,const M*,M*);
    CL_DECL(clFinish, I, M);
    CL_DECL(clReleaseKernel, I, M);
    CL_DECL(clReleaseMemObject, I, M);
    CL_DECL(clReleaseProgram, I, M);
    CL_DECL(clReleaseCommandQueue, I, M);
    CL_DECL(clReleaseContext, I, M);
#undef CL_DECL
    M dev = nullptr, ctx = nullptr, queue = nullptr, program = nullptr;
    M kernelY = nullptr, kernelUV = nullptr;
    M vectorProgram = nullptr, kernelY4 = nullptr, kernelUV4 = nullptr;
    bool vectorReady = false, profiling = false;
    unsigned vectorVerified = 0;
    uint64_t frames = 0;
    M parent = nullptr, y = nullptr, uv = nullptr, dst = nullptr;
    int ion = -1, staging = -1;
    void* mapping = MAP_FAILED;
    size_t mappedBytes = 0, outputBytes = 0;
    U width = 0, height = 0;
    bool initialized = false;
    bool directIon = false;
    long long externalPadding = -1, externalPage = -1;
    bool cachedStaging = false;
    unsigned cacheVerified = 0;
    std::unique_ptr<Impl> uncachedReference;
    CopyTiming copyTiming{};

    explicit Impl(bool cached = false) : cachedStaging(cached) {}

    ~Impl() {
        releaseBuffers();
        releaseVector();
        if (kernelUV && clReleaseKernel) clReleaseKernel(kernelUV);
        if (kernelY && clReleaseKernel) clReleaseKernel(kernelY);
        if (program && clReleaseProgram) clReleaseProgram(program);
        if (queue && clReleaseCommandQueue) clReleaseCommandQueue(queue);
        if (ctx && clReleaseContext) clReleaseContext(ctx);
        if (ion >= 0) close(ion);
        if (lib) dlclose(lib);
    }

    void releaseVector() {
        if (kernelUV4 && clReleaseKernel) clReleaseKernel(kernelUV4);
        if (kernelY4 && clReleaseKernel) clReleaseKernel(kernelY4);
        if (vectorProgram && clReleaseProgram) clReleaseProgram(vectorProgram);
        kernelY4 = kernelUV4 = vectorProgram = nullptr;
        vectorReady = false;
        vectorVerified = 0;
    }

    void logExternalMemory() {
        if (!clGetDeviceInfo) return;
        auto number = [&](U param) -> long long {
            size_t n=0;
            if (clGetDeviceInfo(dev,param,0,nullptr,&n)) return -1;
            if (n==sizeof(U)) {
                U value=0;
                if (!clGetDeviceInfo(dev,param,n,&value,nullptr)) return value;
            } else if (n==sizeof(uint64_t)) {
                uint64_t value=0;
                if (!clGetDeviceInfo(dev,param,n,&value,nullptr) && value<=0x7fffffff)
                    return static_cast<long long>(value);
            }
            return -1;
        };
        size_t n=0;
        if (clGetDeviceInfo(dev,0x1030,0,nullptr,&n) || !n || n>65536) return;
        std::vector<char> ext(n+1,0);
        if (clGetDeviceInfo(dev,0x1030,n,ext.data(),nullptr)) return;
        externalPadding=number(0x40a0);
        externalPage=number(0x40a1);
        directIon=strstr(ext.data(),"cl_qcom_ion_host_ptr")!=nullptr;
        ALOGI("TP10 external memory: padding=%lld page=%lld ion=%d anb=%d ahb=%d",
              externalPadding,externalPage,directIon,
              strstr(ext.data(),"cl_qcom_android_native_buffer_host_ptr")!=nullptr,
              strstr(ext.data(),"cl_qcom_android_ahardwarebuffer_host_ptr")!=nullptr);
    }

    void initVector() {
        char value[PROP_VALUE_MAX]{};
        if (__system_property_get("vendor.camera.pdx217.tp10_vector",value)<=0 ||
            strcmp(value,"1")!=0) return;
        if (!clGetDeviceInfo) return;
        size_t n = 0;
        if (clGetDeviceInfo(dev,0x1030,0,nullptr,&n) || !n || n > 65536) return;
        std::vector<char> ext(n+1,0);
        if (clGetDeviceInfo(dev,0x1030,n,ext.data(),nullptr) ||
            !strstr(ext.data(),"cl_qcom_vector_image_ops")) {
            ALOGW("TP10 vector extension unavailable; using scalar");
            return;
        }
        I rc = 0;
        vectorProgram = clCreateProgramWithSource(ctx,1,&kVectorSource,nullptr,&rc);
        if (rc || !vectorProgram) {
            ALOGW("TP10 vector program unavailable: %d",rc);
            releaseVector();
            return;
        }
        rc = clBuildProgram(vectorProgram,1,&dev,"-cl-std=CL1.2",nullptr,nullptr);
        if (rc) {
            size_t bytes = 0;
            if (!clGetProgramBuildInfo(vectorProgram,dev,0x1183,0,nullptr,&bytes) &&
                bytes <= 65536) {
                std::vector<char> log(bytes+1,0);
                if (!clGetProgramBuildInfo(vectorProgram,dev,0x1183,bytes,log.data(),nullptr))
                    ALOGW("TP10 vector build: %s",log.data());
            }
            ALOGW("TP10 vector build failed: %d; using scalar",rc);
            releaseVector();
            return;
        }
        kernelY4 = clCreateKernel(vectorProgram,"readY4",&rc);
        if (!rc && kernelY4) kernelUV4 = clCreateKernel(vectorProgram,"readUV4",&rc);
        if (rc || !kernelY4 || !kernelUV4) {
            ALOGW("TP10 vector kernel unavailable: %d; using scalar",rc);
            releaseVector();
            return;
        }
        vectorReady = true;
        ALOGI("TP10 vector kernels built; checking three frames against scalar");
    }

    void releaseBuffers() {
        if (queue && clFinish) clFinish(queue);
        if (dst && clReleaseMemObject) clReleaseMemObject(dst);
        if (uv && clReleaseMemObject) clReleaseMemObject(uv);
        if (y && clReleaseMemObject) clReleaseMemObject(y);
        if (parent && clReleaseMemObject) clReleaseMemObject(parent);
        dst = uv = y = parent = nullptr;
        if (mapping != MAP_FAILED) munmap(mapping, mappedBytes);
        if (staging >= 0) close(staging);
        mapping = MAP_FAILED;
        staging = -1;
        mappedBytes = outputBytes = 0;
        width = height = 0;
        vectorVerified = 0;
    }

    bool init() {
        if (initialized) return true;
        lib = dlopen("libOpenCL.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) {
            ALOGE("TP10 OpenCL dlopen failed: %s", dlerror());
            return false;
        }
#define CL_LOAD(name) do { \
    name = reinterpret_cast<decltype(name)>(dlsym(lib, #name)); \
    if (!name) { ALOGE("TP10 missing OpenCL symbol: %s", #name); return false; } \
} while (0)
        CL_LOAD(clGetPlatformIDs); CL_LOAD(clGetDeviceIDs);
        CL_LOAD(clCreateContext); CL_LOAD(clCreateCommandQueue);
        CL_LOAD(clCreateImage); CL_LOAD(clCreateBuffer);
        CL_LOAD(clCreateProgramWithSource); CL_LOAD(clBuildProgram);
        CL_LOAD(clGetProgramBuildInfo); CL_LOAD(clCreateKernel);
        CL_LOAD(clSetKernelArg); CL_LOAD(clEnqueueNDRangeKernel);
        CL_LOAD(clEnqueueReadBuffer); CL_LOAD(clFinish);
        CL_LOAD(clReleaseKernel); CL_LOAD(clReleaseMemObject);
        CL_LOAD(clReleaseProgram); CL_LOAD(clReleaseCommandQueue);
        CL_LOAD(clReleaseContext);
#undef CL_LOAD
        clGetDeviceInfo = reinterpret_cast<decltype(clGetDeviceInfo)>(dlsym(lib,"clGetDeviceInfo"));
        clGetEventProfilingInfo = reinterpret_cast<decltype(clGetEventProfilingInfo)>(
                dlsym(lib,"clGetEventProfilingInfo"));
        clReleaseEvent = reinterpret_cast<decltype(clReleaseEvent)>(dlsym(lib,"clReleaseEvent"));
        M platform = nullptr;
        I rc = 0;
        if (!check("platform", clGetPlatformIDs(1,&platform,nullptr)) ||
            !check("GPU", clGetDeviceIDs(platform,4,1,&dev,nullptr))) return false;
        ctx = clCreateContext(nullptr,1,&dev,nullptr,nullptr,&rc);
        if (!check("context",rc) || !ctx) return false;
        profiling = clGetEventProfilingInfo && clReleaseEvent;
        queue = clCreateCommandQueue(ctx,dev,profiling ? kQueueProfiling : 0,&rc);
        if ((rc || !queue) && profiling) {
            if (queue) clReleaseCommandQueue(queue);
            profiling = false;
            queue = clCreateCommandQueue(ctx,dev,0,&rc);
        }
        if (!check("queue",rc) || !queue) return false;
        ALOGI("TP10 timing: event profiling=%d",profiling);
        program = clCreateProgramWithSource(ctx,1,&kSource,nullptr,&rc);
        if (!check("program",rc) || !program) return false;
        rc = clBuildProgram(program,1,&dev,"-cl-std=CL1.2",nullptr,nullptr);
        if (rc) {
            size_t n = 0;
            if (!clGetProgramBuildInfo(program,dev,0x1183,0,nullptr,&n) && n <= 65536) {
                std::vector<char> log(n+1, '\0');
                if (!clGetProgramBuildInfo(program,dev,0x1183,n,log.data(),nullptr))
                    ALOGE("TP10 OpenCL build log: %s", log.data());
            }
            return check("build",rc);
        }
        kernelY = clCreateKernel(program,"readY",&rc);
        if (!check("readY kernel",rc) || !kernelY) return false;
        kernelUV = clCreateKernel(program,"readUV",&rc);
        if (!check("readUV kernel",rc) || !kernelUV) return false;
        ion = open("/dev/ion",O_RDONLY | O_CLOEXEC);
        if (ion < 0) {
            ALOGE("TP10 open ION failed: %d",errno);
            return false;
        }
        logExternalMemory();
        initVector();
        initialized = true;
        return true;
    }

    bool loadSource(const void* source, size_t bytes) {
        const auto begin=Clock::now();
        if (!syncBuffer(staging,DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE)) return false;
        const auto copy=Clock::now();
        memcpy(mapping,source,bytes);
        const auto pad=Clock::now();
        memset(static_cast<uint8_t*>(mapping)+bytes,0,mappedBytes-bytes);
        const auto end=Clock::now();
        const bool ok=syncBuffer(staging,DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
        const auto done=Clock::now();
        auto ms=[](auto a,auto b) {
            return std::chrono::duration<double,std::milli>(b-a).count();
        };
        copyTiming={ms(begin,copy),ms(copy,pad),ms(pad,end),ms(end,done)};
        return ok;
    }

    bool prepare(U w, U h, size_t bytes, size_t outBytes, const void* source) {
        if (width == w && height == h && dst) return loadSource(source,bytes);
        releaseBuffers();
        const U mask = ionMask(ion);
        if (!mask) return false;
        mappedBytes = (bytes + 65536 + 4095) & ~size_t(4095);
        // ION_FLAG_CACHED requires a matching OpenCL host cache policy.
        Alloc a{mappedBytes,mask,cachedStaging ? 1U : 0U,0,0};
        if (ioctl(ion, _IOWR('I', 0, Alloc), &a)) {
            ALOGE("TP10 ION allocation failed: %d",errno);
            return false;
        }
        staging = static_cast<int>(a.fd);
        mapping = mmap(nullptr,mappedBytes,PROT_READ | PROT_WRITE,MAP_SHARED,staging,0);
        if (mapping == MAP_FAILED) {
            ALOGE("TP10 staging mmap failed: %d",errno);
            return false;
        }
        if (!loadSource(source,bytes)) return false;
        IonPtr ptr{0x40a8,cachedStaging ? 0x40a5U : 0x40a4U,staging,mapping};
        I rc = 0;
        auto image = [&](U order,F flags,M ancestor) {
            Format f{order,0x415d};
            Desc d{};
            d.type = 0x10f1;
            d.w=w; d.h=h; d.parent=ancestor;
            M obj=clCreateImage(ctx,flags,&f,&d,ancestor ? nullptr : &ptr,&rc);
            if (!check("create TP10 image",rc)) {
                if (obj) clReleaseMemObject(obj);
                return static_cast<M>(nullptr);
            }
            return obj;
        };
        parent=image(0x414b,RO | EXT | HOST,nullptr);
        if (!parent) return false;
        y=image(0x414c,RO,parent);
        if (!y) return false;
        uv=image(0x414d,RO,parent);
        if (!uv) return false;
        dst=clCreateBuffer(ctx,RW,outBytes,nullptr,&rc);
        if (!check("create P010 output",rc) || !dst) return false;
        width=w; height=h; outputBytes=outBytes;
        ALOGI("TP10 reusable buffers ready: %ux%u compressed=%zu output=%zu cache=%s",
              width,height,bytes,outputBytes,cachedStaging ? "writeback" : "uncached");
        return true;
    }

    bool run(M kernel, M image, size_t w, size_t h, M* event) {
        const size_t global[] = {w,h};
        return check("image arg",clSetKernelArg(kernel,0,sizeof(image),&image)) &&
               check("output arg",clSetKernelArg(kernel,1,sizeof(dst),&dst)) &&
               check("dispatch",clEnqueueNDRangeKernel(queue,kernel,2,nullptr,
                     global,nullptr,0,nullptr,event));
    }

    double eventMs(M event) {
        uint64_t start = 0, end = 0;
        if (!event ||
            clGetEventProfilingInfo(event,0x1282,sizeof(start),&start,nullptr) ||
            clGetEventProfilingInfo(event,0x1283,sizeof(end),&end,nullptr) || end < start)
            return -1;
        return (end-start)/1000000.0;
    }

    bool execute(bool vector, std::vector<uint16_t>& out, bool sample, Timing& t) {
        const auto begin = Clock::now();
        out.resize(outputBytes/2);
        M events[3]{};
        const bool eventsEnabled = sample && profiling;
        const bool ok = run(vector ? kernelY4 : kernelY,y,
                            vector ? width/4 : width,height,eventsEnabled ? &events[0] : nullptr) &&
                        run(vector ? kernelUV4 : kernelUV,uv,
                            vector ? width/4 : width/2,vector ? height/4 : height/2,
                            eventsEnabled ? &events[1] : nullptr) &&
                        check("readback",clEnqueueReadBuffer(queue,dst,1,0,outputBytes,
                                out.data(),0,nullptr,eventsEnabled ? &events[2] : nullptr));
        if (!ok) clFinish(queue);
        t.wall = wallMs(begin);
        if (ok && eventsEnabled) {
            t.y = eventMs(events[0]); t.uv = eventMs(events[1]); t.read = eventMs(events[2]);
        }
        for (auto e : events) if (e) clReleaseEvent(e);
        if (!ok) out.clear();
        return ok;
    }

    void releaseDirectInput() {
        if (uv) clReleaseMemObject(uv);
        if (y) clReleaseMemObject(y);
        if (parent) clReleaseMemObject(parent);
        uv=y=parent=nullptr;
        if (mapping!=MAP_FAILED) munmap(mapping,mappedBytes);
        if (staging>=0) close(staging);
        mapping=MAP_FAILED;
        staging=-1;
        mappedBytes=0;
    }

    DirectResult convertDirect(int fd,size_t bytes,U w,U h,U flags,
                               std::vector<uint16_t>& out) {
        // Only the known nonsecure, uncached Qualcomm ION UBWC layout is eligible.
        constexpr U usesIon=0x00000008, cached=0x00000200;
        constexpr U secure=0x00000400, protectedBuffer=0x00004000, ubwc=0x08000000;
        if (fd<0 || !w || !h || (w&1) || (h&1) || w>8192 || h>8192 ||
            (flags&(usesIon|ubwc))!=(usesIon|ubwc) ||
            (flags&(cached|secure|protectedBuffer))) {
            ALOGW("TP10 direct: unsupported source flags=0x%x",flags);
            return DirectResult::FALLBACK;
        }
        const size_t outBytes=size_t(w)*h*3;
        if (!bytes || bytes>kMaxCompressed || outBytes>kMaxOutput ||
            bytes!=VENUS_BUFFER_SIZE(COLOR_FMT_NV12_BPP10_UBWC,w,h))
            return DirectResult::FALLBACK;
        if (!init() || !directIon || externalPadding!=0 ||
            externalPage<=0 || externalPage>65536 ||
            bytes%static_cast<size_t>(externalPage)) {
            ALOGW("TP10 direct: external memory requirements not met");
            return DirectResult::FALLBACK;
        }
        struct stat st{};
        if (fstat(fd,&st)!=0) return DirectResult::FALLBACK;
        const off_t actual=st.st_size ? st.st_size : lseek(fd,0,SEEK_END);
        if (actual!=static_cast<off_t>(bytes)) {
            ALOGW("TP10 direct: allocation size mismatch: actual=%lld expected=%zu",
                  static_cast<long long>(actual),bytes);
            return DirectResult::FALLBACK;
        }
        const auto start=Clock::now();
        if (!dst || width!=w || height!=h) {
            releaseBuffers();
            I rc=0;
            dst=clCreateBuffer(ctx,RW,outBytes,nullptr,&rc);
            if (!check("direct P010 output",rc) || !dst) return DirectResult::FALLBACK;
            width=w; height=h; outputBytes=outBytes;
        }
        // Reimport each completed frame to avoid stale external image contents.
        staging=fcntl(fd,F_DUPFD_CLOEXEC,0);
        if (staging<0) return DirectResult::FALLBACK;
        mappedBytes=bytes;
        mapping=mmap(nullptr,bytes,PROT_READ,MAP_SHARED,staging,0);
        if (mapping==MAP_FAILED ||
            reinterpret_cast<uintptr_t>(mapping)%static_cast<size_t>(externalPage)) {
            releaseDirectInput();
            return DirectResult::FALLBACK;
        }
        IonPtr ptr{0x40a8,0x40a4,staging,mapping};
        I rc=0;
        auto image=[&](U order,F memFlags,M ancestor) {
            Format f{order,0x415d};
            Desc d{};
            d.type=0x10f1;
            d.w=w; d.h=h; d.parent=ancestor;
            M obj=clCreateImage(ctx,memFlags,&f,&d,ancestor ? nullptr : &ptr,&rc);
            if (!check("direct TP10 image",rc)) {
                if (obj) clReleaseMemObject(obj);
                return static_cast<M>(nullptr);
            }
            return obj;
        };
        parent=image(0x414b,RO|EXT|HOST,nullptr);
        if (parent) y=image(0x414c,RO,parent);
        if (y) uv=image(0x414d,RO,parent);
        if (!uv) {
            ALOGW("TP10 direct: import rejected flags=0x%x",flags);
            releaseDirectInput();
            return DirectResult::FALLBACK;
        }
        const double importMs=wallMs(start);
        const bool sample=frames<3 || (frames+1)%60==0;
        Timing timing{};
        const bool ok=execute(false,out,sample,timing);
        // The blocking readback and queue drain end GPU access before buffer reuse.
        if (clFinish(queue)!=0) {
            ALOGE("TP10 direct: GPU completion uncertain; poisoning session");
            return DirectResult::FATAL;
        }
        releaseDirectInput();
        if (!ok) return DirectResult::FALLBACK;
        ++frames;
        if (sample)
            ALOGI("TP10 direct timing: %ux%u frame=%llu import=%.2fms "
                  "compute+read=%.2fms gpuY=%.2fms gpuUV=%.2fms gpuRead=%.2fms total=%.2fms",
                  w,h,static_cast<unsigned long long>(frames),importMs,timing.wall,
                  timing.y,timing.uv,timing.read,wallMs(start));
        return DirectResult::OK;
    }

    bool convert(const void* source, size_t bytes, U w, U h, std::vector<uint16_t>& out) {
        if (!source || !w || !h || (w & 1) || (h & 1) || w > 8192 || h > 8192)
            return false;
        const size_t expected=VENUS_BUFFER_SIZE(COLOR_FMT_NV12_BPP10_UBWC,w,h);
        const size_t outBytes=size_t(w)*h*3;
        if (!expected || expected != bytes || bytes > kMaxCompressed ||
            outBytes > kMaxOutput) {
            ALOGE("TP10 invalid frame: %ux%u input=%zu expected=%zu",w,h,bytes,expected);
            return false;
        }
        if (!init()) return false;
        const auto begin = Clock::now();
        if (!prepare(w,h,bytes,outBytes,source)) return false;
        const double stagingMs = wallMs(begin);
        const bool sample = frames < 3 || (frames+1)%60 == 0;
        Timing t{};
        const bool eligible = vectorReady && !(w%4) && !(h%4);
        bool usedVector = false;
        if (eligible && vectorVerified < 3) {
            // Verify both kernels on the very same compressed frame.
            if (!execute(false,out,sample,t)) return false;
            Timing trial{};
            std::vector<uint16_t> candidate;
            if (!execute(true,candidate,true,trial)) {
                ALOGW("TP10 vector execution failed during verification; using scalar");
                releaseVector();
            } else {
                size_t mismatch = 0, first = 0;
                for (size_t i=0;i<out.size();++i)
                    if (out[i]!=candidate[i]) {
                        if (!mismatch) first=i;
                        ++mismatch;
                    }
                if (mismatch) {
                    ALOGW("TP10 vector mismatch=%zu/%zu first=%zu scalar=%u vector=%u; using scalar",
                          mismatch,out.size(),first,unsigned(out[first]),unsigned(candidate[first]));
                    releaseVector();
                } else {
                    ++vectorVerified;
                    ALOGI("TP10 vector match %u/3 samples=%zu scalar=%.2fms vector=%.2fms",
                          vectorVerified,out.size(),t.wall,trial.wall);
                    if (vectorVerified==3) ALOGI("TP10 vector active");
                }
            }
        } else if (eligible) {
            if (execute(true,out,sample,t)) usedVector = true;
            else {
                ALOGW("TP10 vector runtime failure; retrying scalar");
                releaseVector();
                t = {};
                if (!execute(false,out,sample,t)) return false;
            }
        } else if (!execute(false,out,sample,t)) {
            return false;
        }
        ++frames;
        if (sample) {
            ALOGI("TP10 timing: %ux%u frame=%llu mode=%s staging=%.2fms compute+read=%.2fms "
                  "gpuY=%.2fms gpuUV=%.2fms gpuRead=%.2fms",
                  w,h,static_cast<unsigned long long>(frames),
                  usedVector ? "vector" : "scalar",stagingMs,t.wall,t.y,t.uv,t.read);
            ALOGI("TP10 cache timing: %ux%u frame=%llu cache=%s syncStart=%.2fms "
                  "memcpy=%.2fms pad=%.2fms syncEnd=%.2fms",
                  w,h,static_cast<unsigned long long>(frames),
                  cachedStaging ? "writeback" : "uncached",
                  copyTiming.begin,copyTiming.copy,copyTiming.pad,copyTiming.end);
        }
        return true;
    }
};

Tp10Converter::Tp10Converter() = default;
Tp10Converter::~Tp10Converter() = default;

bool Tp10Converter::convert(const void* source,size_t bytes,U width,U height,
                            std::vector<uint16_t>& output) {
    if (!mImpl) mImpl.reset(new(std::nothrow) Impl(requestCachedStaging()));
    if (!mImpl) return false;
    if (mImpl->cachedStaging) {
        const bool converted=mImpl->convert(source,bytes,width,height,output);
        if (converted && mImpl->cacheVerified<3) {
            // Keep both staging allocations across frames to test repeated cache synchronization.
            if (!mImpl->uncachedReference)
                mImpl->uncachedReference.reset(new(std::nothrow) Impl(false));
            std::vector<uint16_t> reference;
            if (!mImpl->uncachedReference ||
                !mImpl->uncachedReference->convert(source,bytes,width,height,reference)) {
                ALOGE("TP10 cache reference failed");
                mImpl.reset();
                output.clear();
                return false;
            }
            if (output!=reference) {
                ALOGW("TP10 cache mismatch; using verified uncached result");
                output.swap(reference);
                auto fallback=std::move(mImpl->uncachedReference);
                mImpl=std::move(fallback);
            } else {
                ++mImpl->cacheVerified;
                ALOGI("TP10 cache match %u/3 samples=%zu",
                      mImpl->cacheVerified,output.size());
                if (mImpl->cacheVerified==3) {
                    mImpl->uncachedReference.reset();
                    ALOGI("TP10 cache writeback active");
                }
            }
            return true;
        }
        if (converted) return true;
        ALOGW("TP10 cached staging failed; retrying uncached");
        auto fallback=std::move(mImpl->uncachedReference);
        mImpl=std::move(fallback);
        if (!mImpl) mImpl.reset(new(std::nothrow) Impl(false));
    }
    if (!mImpl || !mImpl->convert(source,bytes,width,height,output)) {
        mImpl.reset();
        output.clear();
        return false;
    }
    return true;
}

Tp10Converter::DirectResult Tp10Converter::convertDmaBuf(
        int fd,size_t bytes,U width,U height,U privateFlags,std::vector<uint16_t>& output) {
    if (!mDirectImpl) mDirectImpl.reset(new(std::nothrow) Impl(false));
    if (!mDirectImpl) return DirectResult::FALLBACK;
    const auto result=mDirectImpl->convertDirect(fd,bytes,width,height,privateFlags,output);
    if (result!=DirectResult::OK) output.clear();
    if (result==DirectResult::FALLBACK) mDirectImpl.reset();
    return result;
}

void Tp10Converter::resetDirect() {
    mDirectImpl.reset();
}

} // namespace pdx217
