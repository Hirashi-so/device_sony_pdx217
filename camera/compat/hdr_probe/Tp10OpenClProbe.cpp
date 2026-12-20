#define main c2d_probe_main
#include "HdrProbe.cpp"
#undef main

#include <vector>
#include <algorithm>

namespace {
using I = int32_t;
using U = uint32_t;
using F = uint64_t;
using M = void*;

struct Format {
    U order, type;
};

struct Desc {
    U type;
    size_t w, h, d, a, row, slice;
    U mip, samples;
    M parent;
};

struct IonPtr {
    U type, cache;
    int fd;
    void* ptr;
};

U CW = 1024;
U CH = 256;
U CN = CW * CH * 3 / 2;

constexpr F RO = 4;
constexpr F WO = 2;
constexpr F RW = 1;
constexpr F EXT = 1ULL << 29;
constexpr F HOST = 8;

const char* source = R"CLC(
const sampler_t s =
    CLK_NORMALIZED_COORDS_FALSE |
    CLK_ADDRESS_CLAMP_TO_EDGE |
    CLK_FILTER_NEAREST;

__kernel void readY(
    read_only image2d_t src,
    __global ushort* dst) {

    uint x = get_global_id(0);
    uint y = get_global_id(1);

    dst[y*get_global_size(0)+x] =
        convert_ushort_sat_rte(
            read_imagef(src,s,(int2)(x,y)).x * 1023.0f) << 6;
}

__kernel void readUV(
    read_only image2d_t src,
    __global ushort* dst) {

    uint x = get_global_id(0);
    uint y = get_global_id(1);
    uint width = 2 * get_global_size(0);
    uint height = 2 * get_global_size(1);
    uint i = width * height + y * width + 2*x;

    float2 p = read_imagef(src,s,(int2)(x,y)).xy;

    dst[i] = convert_ushort_sat_rte(p.x*1023.0f) << 6;
    dst[i+1] = convert_ushort_sat_rte(p.y*1023.0f) << 6;
}
)CLC";
}

int main(int argc, char** argv) {
    if (argc != 3 && argc != 5) {
        fprintf(stderr, "Usage: %s input.tp10 output.p010 [width height]\n", argv[0]);
        return 1;
    }

    if (argc == 5) {
        auto dimension = [](const char* value) -> U {
            char* end = nullptr;
            errno = 0;
            unsigned long n = strtoul(value, &end, 10);
            if (errno || end == value || *end || !n || n > 8192 || (n & 1)) return 0;
            return static_cast<U>(n);
        };
        CW = dimension(argv[3]);
        CH = dimension(argv[4]);
        if (!CW || !CH) {
            fprintf(stderr, "Invalid even dimensions\n");
            return 1;
        }
        CN = CW * CH * 3 / 2;
    }
    printf("Frame size: %ux%u\n", CW, CH);

    setvbuf(stdout, nullptr, _IONBF, 0);

    M lib = dlopen("libOpenCL.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        puts(dlerror());
        return 1;
    }

#define CL(name, ret, ...) \
    auto name = sym<ret(*)(__VA_ARGS__)>(lib, #name)

    CL(clGetPlatformIDs,I,U,M*,U*);
    CL(clGetDeviceIDs,I,M,F,U,M*,U*);
    CL(clGetDeviceInfo,I,M,U,size_t,void*,size_t*);
    CL(clCreateContext,M,const intptr_t*,U,const M*,
       void(*)(const char*,const void*,size_t,void*),void*,I*);
    CL(clCreateCommandQueue,M,M,M,F,I*);
    CL(clCreateImage,M,M,F,const Format*,const Desc*,void*,I*);
    CL(clCreateBuffer,M,M,F,size_t,void*,I*);
    CL(clCreateProgramWithSource,M,M,U,const char**,const size_t*,I*);
    CL(clBuildProgram,I,M,U,const M*,const char*,void(*)(M,void*),void*);
    CL(clGetProgramBuildInfo,I,M,M,U,size_t,void*,size_t*);
    CL(clCreateKernel,M,M,const char*,I*);
    CL(clSetKernelArg,I,M,U,size_t,const void*);
    CL(clEnqueueNDRangeKernel,I,M,M,U,const size_t*,const size_t*,
       const size_t*,U,const M*,M*);
    CL(clEnqueueReadBuffer,I,M,M,U,size_t,size_t,void*,U,const M*,M*);
    CL(clFinish,I,M);
    CL(clReleaseKernel,I,M);
    CL(clReleaseMemObject,I,M);
    CL(clReleaseProgram,I,M);
    CL(clReleaseCommandQueue,I,M);
    CL(clReleaseContext,I,M);

#undef CL

    M platform = nullptr, dev = nullptr;
    I rc = 0;

    check("platform", clGetPlatformIDs(1,&platform,nullptr));
    check("GPU", clGetDeviceIDs(platform,4,1,&dev,nullptr));

    size_t len = 0;

    check("extensions size",
        clGetDeviceInfo(dev,0x1030,0,nullptr,&len));

    std::vector<char> ext(len+1);

    check("extensions",
        clGetDeviceInfo(dev,0x1030,len,ext.data(),nullptr));

    for (const char* e : {
        "cl_qcom_ion_host_ptr",
        "cl_qcom_compressed_image",
        "cl_qcom_extract_image_plane",
        "cl_qcom_vector_image_ops"
    }) {
        printf("%s: %s\n", e,
            strstr(ext.data(),e) ? "YES" : "NO");
    }

    M ctx = clCreateContext(nullptr,1,&dev,nullptr,nullptr,&rc);
    check("context",rc);

    M queue = clCreateCommandQueue(ctx,dev,0,&rc);
    check("queue",rc);

    M program = clCreateProgramWithSource(
        ctx,1,&source,nullptr,&rc);

    check("program",rc);

    rc = clBuildProgram(
        program,1,&dev,"-cl-std=CL1.2",nullptr,nullptr);

    if (rc) {
        size_t n = 0;

        clGetProgramBuildInfo(program,dev,0x1183,0,nullptr,&n);

        std::vector<char> log(n+1);

        clGetProgramBuildInfo(
            program,dev,0x1183,n,log.data(),nullptr);

        puts(log.data());
        check("kernel build",rc);
    }

    int ion = open("/dev/ion",O_RDWR | O_CLOEXEC);
    if (ion < 0) fail("open ION");

    const size_t bytes = VENUS_BUFFER_SIZE(
        COLOR_FMT_NV12_BPP10_UBWC,CW,CH);

    if (!bytes) return 1;

    Buffer b(ion,getMask(ion),bytes+65536);

    FILE* input = fopen(argv[1], "rb");
    if (!input) fail("open TP10 input");

    b.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
    memset(b.data, 0, b.size);

    size_t received = fread(b.data, 1, bytes, input);
    bool extra = fgetc(input) != EOF;
    bool inputError = ferror(input);
    fclose(input);

    b.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);

    printf("Input size: %zu/%zu\\n", received, bytes);

    if (received != bytes || extra || inputError) {
        puts("Invalid TP10 buffer size");
        return 1;
    }

    IonPtr ptr{0x40a8,0x40a4,b.fd,b.data};

    auto image = [&](U order,F flags,M parent) {
        Format f{order,0x415d};
        Desc d{};

        d.type = 0x10f1;
        d.w = CW;
        d.h = CH;
        d.parent = parent;

        M m = clCreateImage(
            ctx,flags,&f,&d,parent ? nullptr : &ptr,&rc);

        printf("create image 0x%x: %d\n",order,rc);
        check("image",rc);

        return m;
    };

    auto run = [&](const char* name,size_t x,size_t y,
                   M a,M out=nullptr) {

        M k = clCreateKernel(program,name,&rc);
        check(name,rc);

        check("arg0",clSetKernelArg(k,0,sizeof(a),&a));

        if (out)
            check("arg1",clSetKernelArg(k,1,sizeof(out),&out));

        const size_t g[] = {x,y};

        check(name,clEnqueueNDRangeKernel(
            queue,k,2,nullptr,g,nullptr,0,nullptr,nullptr));

        check("finish",clFinish(queue));
        check("release kernel",clReleaseKernel(k));
    };

    puts("========== TP10 UBWC DECODE ==========");

    M p = image(0x414b, RO | EXT | HOST, nullptr);
    M y = image(0x414c, RO, p);
    M uv = image(0x414d, RO, p);

    M dst = clCreateBuffer(
        ctx,RW,CN*sizeof(uint16_t),nullptr,&rc);

    check("output",rc);

    run("readY",CW,CH,y,dst);
    run("readUV",CW/2,CH/2,uv,dst);

    std::vector<uint16_t> result(CN);

    check("readback",clEnqueueReadBuffer(
        queue,dst,1,0,CN*2,result.data(),0,nullptr,nullptr));

    FILE* output = fopen(argv[2], "wb");
    if (!output) fail("open P010 output");

    size_t written = fwrite(
        result.data(), sizeof(uint16_t), CN, output);

    fclose(output);

    printf("Output samples: %zu/%u\\n", written, CN);
    printf("Output bytes: %zu\\n", written * sizeof(uint16_t));

    clReleaseMemObject(dst);
    clReleaseMemObject(y);
    clReleaseMemObject(uv);
    clReleaseMemObject(p);
    clReleaseProgram(program);
    clReleaseCommandQueue(queue);
    clReleaseContext(ctx);

    close(ion);

    puts(written == CN ? "Conversion complete" : "Output write failed");
    return written == CN ? 0 : 1;
}
