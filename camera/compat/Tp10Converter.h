#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pdx217 {

class Tp10Converter {
public:
    Tp10Converter();
    ~Tp10Converter();
    Tp10Converter(const Tp10Converter&) = delete;
    Tp10Converter& operator=(const Tp10Converter&) = delete;

    // The source is a complete linear copy of the compressed DMA-BUF.
    bool convert(const void* source, size_t bytes, uint32_t width, uint32_t height,
                 std::vector<uint16_t>& output);
    enum class DirectResult { OK, FALLBACK, FATAL };

    // The producer fence must be signaled before importing the borrowed DMA-BUF.
    DirectResult convertDmaBuf(int fd, size_t bytes, uint32_t width, uint32_t height,
                               uint32_t privateFlags, std::vector<uint16_t>& output);
    void resetDirect();

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
    std::unique_ptr<Impl> mDirectImpl;
};

} // namespace pdx217
