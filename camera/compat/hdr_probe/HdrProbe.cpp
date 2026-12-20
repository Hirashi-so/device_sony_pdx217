#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/dma-buf.h>
#include "c2d2.h"
#include "msm_media_info.h"

constexpr unsigned W = 1024, H = 256;
constexpr unsigned N = W * H * 3 / 2;

struct Heap {
    char name[32];
    uint32_t type, id, reserved[3];
};

struct Query {
    uint32_t count, reserved;
    uint64_t heaps;
    uint32_t padding[2];
};

struct Alloc {
    uint64_t len;
    uint32_t mask, flags, fd, unused;
};

void fail(const char* msg) {
    perror(msg);
    exit(1);
}

void check(const char* name, int rc) {
    printf("%s: %d\n", name, rc);
    if (rc) exit(2);
}

size_t align4k(size_t n) {
    return (n + 4095) & ~size_t(4095);
}

unsigned getMask(int ion) {
    Heap heaps[32]{};
    Query q{};
    q.count = 32;
    q.heaps = reinterpret_cast<uintptr_t>(heaps);
    if (ioctl(ion, _IOWR('I', 8, Query), &q))
        fail("ION_QUERY");
    for (unsigned i = 0; i < q.count && i < 32; ++i)
        if (heaps[i].type == 0 && heaps[i].id < 32 &&
            strstr(heaps[i].name, "system") &&
            !strstr(heaps[i].name, "secure"))
            return 1U << heaps[i].id;
    exit(1);
}

struct Buffer {
    int fd;
    size_t size;
    uint8_t* data;
    Buffer(int ion, unsigned mask, size_t n) {
        size = align4k(n);
        Alloc a{size, mask, 0, 0, 0};
        if (ioctl(ion, _IOWR('I', 0, Alloc), &a))
            fail("ION_ALLOC");
        fd = a.fd;
        data = static_cast<uint8_t*>(
            mmap(nullptr, size, PROT_READ | PROT_WRITE,
                 MAP_SHARED, fd, 0));
        if (data == MAP_FAILED) fail("mmap");
    }
    void sync(uint64_t flags) {
        dma_buf_sync s{flags};
        if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &s))
            fail("DMA_BUF_SYNC");
    }
    ~Buffer() {
        munmap(data, size);
        close(fd);
    }
};

template<typename T>
T sym(void* lib, const char* name) {
    void* p = dlsym(lib, name);
    if (!p) {
        fprintf(stderr, "Missing symbol: %s\n", name);
        exit(1);
    }
    return reinterpret_cast<T>(p);
}

uint16_t pattern(unsigned i) {
    return (i < W * H
        ? 64 + (i * 17 + i / W) % 877
        : 256 + i * 13 % 513) << 6;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("PROBE_PID=%d\n", getpid());

    void* lib = dlopen("libC2D2.so", RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }

#define LOAD(name) auto name = sym<decltype(&::name)>(lib, #name)
    LOAD(c2dCreateSurface);
    LOAD(c2dUpdateSurface);
    LOAD(c2dMapAddr);
    LOAD(c2dUnMapAddr);
    LOAD(c2dDraw);
    LOAD(c2dFinish);
    LOAD(c2dDestroySurface);
#undef LOAD

    int ion = open("/dev/ion", O_RDWR | O_CLOEXEC);
    if (ion < 0) fail("open ION");
    unsigned mask = getMask(ion);

    unsigned fmt = COLOR_FMT_NV12_BPP10_UBWC;
    unsigned stride = VENUS_Y_STRIDE(fmt, W);
    size_t uv =
        align4k(size_t(stride) * VENUS_Y_SCANLINES(fmt, H)) +
        align4k(size_t(VENUS_Y_META_STRIDE(fmt, W)) *
                VENUS_Y_META_SCANLINES(fmt, H));
    size_t size = VENUS_BUFFER_SIZE(fmt, W, H);

    printf("TP10 stride=%u UV=%zu size=%zu\n", stride, uv, size);
    if (!stride || !uv || size <= uv) return 1;

    Buffer in(ion, mask, N * 2);
    Buffer tp(ion, mask, size);
    Buffer out(ion, mask, N * 2);

    in.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
    auto* input = reinterpret_cast<uint16_t*>(in.data);
    for (unsigned i = 0; i < N; ++i) input[i] = pattern(i);
    in.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);

    out.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
    memset(out.data, 0, out.size);
    out.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);

    auto surface = [&](Buffer& b, unsigned format,
                       unsigned pitch, size_t offset,
                       unsigned usage, void** gpu) {
        C2D_YUV_SURFACE_DEF d{};
        d.format = format;
        d.width = W;
        d.height = H;
        d.stride0 = d.stride1 = pitch;
        d.plane0 = d.phys0 = reinterpret_cast<void*>(0xaaaaaaaaUL);
        d.plane1 = d.phys1 = d.plane0;
        unsigned id = 0;
        check("create", c2dCreateSurface(&id, usage,
            static_cast<C2D_SURFACE_TYPE>(
                C2D_SURFACE_YUV_HOST |
                C2D_SURFACE_WITH_PHYS |
                C2D_SURFACE_WITH_PHYS_DUMMY), &d));
        check("map", c2dMapAddr(b.fd, b.data, b.size, 0, 3, gpu));
        d.plane0 = b.data;
        d.plane1 = b.data + offset;
        d.phys0 = *gpu;
        d.phys1 = static_cast<uint8_t*>(*gpu) + offset;
        check("update", c2dUpdateSurface(id, usage,
            static_cast<C2D_SURFACE_TYPE>(
                C2D_SURFACE_YUV_HOST |
                C2D_SURFACE_WITH_PHYS), &d));
        return id;
    };

    auto convert = [&](Buffer& src, unsigned sf,
                       unsigned ss, size_t su,
                       Buffer& dst, unsigned df,
                       unsigned ds, size_t du) {
        void *sg, *dg;
        unsigned s = surface(src, sf, ss, su, C2D_SOURCE, &sg);
        unsigned d = surface(dst, df, ds, du, C2D_TARGET, &dg);
        auto query = reinterpret_cast<
            decltype(&::c2dGetDriverCapabilities)>(
                dlsym(lib, "c2dGetDriverCapabilities"));

        if (query) {
            C2D_DRIVER_INFO info{};
            int rc = query(&info);

            printf("Driver capabilities: rc=%d mask=0x%x\n",
                   rc, info.capabilities_mask);

            if (!rc)
                printf("UBWC capability: %s\n",
                    info.capabilities_mask &
                    C2D_DRIVER_SUPPORTS_UBWC_COMPRESSED_OP
                    ? "YES" : "NO");
        }

        C2D_OBJECT o{};
        o.surface_id = s;
        o.config_mask = C2D_ALPHA_BLEND_NONE |
                        C2D_NO_BILINEAR_BIT |
                        C2D_NO_ANTIALIASING_BIT |
                        C2D_SOURCE_RECT_BIT |
                        C2D_TARGET_RECT_BIT;
        o.source_rect.width = W << 16;
        o.source_rect.height = H << 16;
        o.target_rect = o.source_rect;
        check("draw", c2dDraw(d, 0, nullptr, 0, 0, &o, 1));
        check("finish", c2dFinish(d));
        check("unmap src", c2dUnMapAddr(sg));
        check("unmap dst", c2dUnMapAddr(dg));
        check("destroy src", c2dDestroySurface(s));
        check("destroy dst", c2dDestroySurface(d));
    };


    unsigned p010 = C2D_COLOR_FORMAT_420_P010;
    unsigned tp10 = C2D_COLOR_FORMAT_420_TP10 |
                    C2D_FORMAT_UBWC_COMPRESSED;
    unsigned nv12 = C2D_COLOR_FORMAT_420_NV12;

    auto fill = [&](Buffer& b, uint8_t value) {
        b.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
        memset(b.data, value, b.size);
        b.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
    };

    auto verify = [&](const char* name, Buffer& b) {
        b.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);

        auto* result = reinterpret_cast<uint16_t*>(b.data);

        unsigned errors = 0;
        unsigned rawErrors = 0;
        unsigned lowBits = 0;
        unsigned maxDiff = 0;
        unsigned zeros = 0;
        unsigned untouched = 0;

        printf("\n========== %s RESULT ==========\n", name);

        for (unsigned i = 0; i < N; ++i) {
            unsigned expected = pattern(i);
            unsigned actual = result[i];
            unsigned a = expected >> 6;
            unsigned b = actual >> 6;
            unsigned diff = a > b ? a - b : b - a;

            errors += diff != 0;
            rawErrors += expected != actual;
            lowBits += (a & 3) != (b & 3);
            zeros += actual == 0;
            untouched += actual == 0xa5a5;

            if (diff > maxDiff) maxDiff = diff;

            if (i < 12)
                printf("[%u] expected=%04x actual=%04x\n",
                       i, expected, actual);
        }

        b.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

        printf("Samples: %u\n", N);
        printf("10-bit mismatches: %u\n", errors);
        printf("Raw mismatches: %u\n", rawErrors);
        printf("Maximum difference: %u\n", maxDiff);
        printf("Low-bit mismatches: %u\n", lowBits);
        printf("Zero samples: %u\n", zeros);
        printf("Untouched samples: %u\n", untouched);
        puts(rawErrors ? "FAIL" : "PASS");

        return rawErrors;
    };

    Buffer nvIn(ion, mask, N);
    Buffer nvOut(ion, mask, N);

    auto nvPattern = [](unsigned i) {
        return static_cast<uint8_t>(
            16 + (i * 13 + i / W) % 220);
    };

    nvIn.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
    for (unsigned i = 0; i < N; ++i)
        nvIn.data[i] = nvPattern(i);
    nvIn.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);


    if (argc > 1) {
        bool tpTarget = !strcmp(argv[1], "nv12-tp10");
        bool pSource = !strcmp(argv[1], "p010-ubwc");

        if (!tpTarget && !pSource &&
            strcmp(argv[1], "nv12-ubwc")) {
            fprintf(stderr, "Unknown test: %s\n", argv[1]);
            return 1;
        }

        unsigned vf = tpTarget
            ? COLOR_FMT_NV12_BPP10_UBWC
            : COLOR_FMT_NV12_UBWC;

        unsigned cf = tpTarget
            ? tp10
            : nv12 | C2D_FORMAT_UBWC_COMPRESSED;

        unsigned pitch = VENUS_Y_STRIDE(vf, W);
        size_t offset =
            align4k(size_t(pitch) * VENUS_Y_SCANLINES(vf, H)) +
            align4k(size_t(VENUS_Y_META_STRIDE(vf, W)) *
                    VENUS_Y_META_SCANLINES(vf, H));

        size_t length = VENUS_BUFFER_SIZE(vf, W, H);
        if (!pitch || !offset || length <= offset)
            return 1;

        Buffer compressed(ion, mask, length);
        fill(compressed, 0);

        printf("\n========== %s ==========\n", argv[1]);
        printf("Format=0x%x stride=%u UV=%zu size=%zu\n",
               cf, pitch, offset, length);

        convert(pSource ? in : nvIn,
                pSource ? p010 : nv12,
                pSource ? W * 2 : W,
                pSource ? W * H * 2 : W * H,
                compressed, cf, pitch, offset);

        compressed.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);

        size_t nonzero = 0;
        for (size_t i = 0; i < length; ++i)
            nonzero += compressed.data[i] != 0;

        compressed.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

        printf("UBWC nonzero bytes: %zu / %zu\n",
               nonzero, length);

        if (!nonzero) {
            puts("FAIL: UBWC output not populated");
            return 3;
        }

        puts("========== UBWC DECODE ==========");

        if (tpTarget) {
            fill(out, 0);

            convert(compressed, cf, pitch, offset,
                    out, p010, W * 2, W * H * 2);

            out.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);

            auto* samples =
                reinterpret_cast<uint16_t*>(out.data);

            unsigned nonzeroSamples = 0;
            for (unsigned i = 0; i < N; ++i)
                nonzeroSamples += samples[i] != 0;

            printf("Decoded nonzero samples: %u / %u\n",
                   nonzeroSamples, N);

            for (unsigned i = 0; i < 16; ++i)
                printf("[%u] raw=%04x\n",
                       i, unsigned(samples[i]));

            out.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

            return nonzeroSamples ? 0 : 3;
        }

        fill(nvOut, 0);

        convert(compressed, cf, pitch, offset,
                nvOut, nv12, W, W * H);

        nvOut.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);

        unsigned errors = 0, nonzeroSamples = 0;
        for (unsigned i = 0; i < N; ++i) {
            nonzeroSamples += nvOut.data[i] != 0;
            errors += nvOut.data[i] != nvPattern(i);
        }

        nvOut.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

        printf("Decoded nonzero samples: %u / %u\n",
               nonzeroSamples, N);

        if (!pSource)
            printf("Roundtrip mismatches: %u / %u\n",
                   errors, N);

        return (!nonzeroSamples ||
                (!pSource && errors)) ? 3 : 0;
    }

    fill(nvOut, 0);

    puts("\n========== NV12 -> NV12 ==========");
    convert(nvIn, nv12, W, W * H,
            nvOut, nv12, W, W * H);

    nvOut.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);

    unsigned nvErrors = 0, nvZeros = 0;

    for (unsigned i = 0; i < N; ++i) {
        nvErrors += nvOut.data[i] != nvPattern(i);
        nvZeros += nvOut.data[i] == 0;
    }

    nvOut.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

    printf("NV12 mismatches: %u / %u\n", nvErrors, N);
    printf("NV12 zero samples: %u\n", nvZeros);

    puts("\n========== P010 -> P010 ==========");
    fill(out, 0xa5);
    convert(in, p010, W * 2, W * H * 2,
            out, p010, W * 2, W * H * 2);

    unsigned p010Errors = verify("P010 COPY", out);

    puts("\n========== P010 -> TP10 ==========");
    fill(tp, 0);

    convert(in, p010, W * 2, W * H * 2,
            tp, tp10, stride, uv);

    tp.sync(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);

    size_t yMeta = align4k(
        size_t(VENUS_Y_META_STRIDE(fmt, W)) *
        VENUS_Y_META_SCANLINES(fmt, H));

    size_t uvMeta = align4k(
        size_t(VENUS_UV_META_STRIDE(fmt, W)) *
        VENUS_UV_META_SCANLINES(fmt, H));

    if (yMeta > uv || uv + uvMeta > tp.size) {
        fprintf(stderr, "Invalid UBWC layout\n");
        return 2;
    }

    auto inspect = [&](const char* name,
                       size_t begin, size_t end) {
        size_t written = 0;

        for (size_t i = begin; i < end; ++i)
            written += tp.data[i] != 0;

        printf("%s: %zu / %zu nonzero bytes\n",
               name, written, end - begin);

        return written;
    };

    puts("\n========== TP10 BUFFER ==========");

    size_t written = 0;
    written += inspect("Y metadata", 0, yMeta);
    written += inspect("Y data", yMeta, uv);
    written += inspect("UV metadata", uv, uv + uvMeta);
    written += inspect("UV data", uv + uvMeta, tp.size);

    tp.sync(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);

    if (!written) {
        puts("FAIL: TP10 buffer was not populated");
        close(ion);
        return 3;
    }

    puts("\n========== TP10 -> P010 ==========");

    fill(out, 0xa5);

    convert(tp, tp10, stride, uv,
            out, p010, W * 2, W * H * 2);

    unsigned tpErrors = verify("TP10 ROUNDTRIP", out);

    puts("\n========== SUMMARY ==========");
    printf("NV12: %s\n", nvErrors ? "FAIL" : "PASS");
    printf("P010: %s\n", p010Errors ? "FAIL" : "PASS");
    printf("TP10: %s\n", tpErrors ? "FAIL" : "PASS");

    close(ion);
    return (nvErrors || p010Errors || tpErrors) ? 3 : 0;
}
