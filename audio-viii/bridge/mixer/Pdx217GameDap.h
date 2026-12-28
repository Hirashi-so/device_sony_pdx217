// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <media/BufferProviders.h>

namespace android {
std::unique_ptr<PassthruBufferProvider> createPdx217GameDap(
        audio_channel_mask_t input, audio_channel_mask_t output,
        uint32_t rate, int32_t session, size_t frames);
}
