#pragma once
#include <cstddef>
#include <cstdint>

namespace pdx217 {

// Run only on an owned snapshot, never on a buffer returned to the framework.
void runHdrRuntimeProbe(const void* pixels, size_t bytes, uint32_t width, uint32_t height);

}
