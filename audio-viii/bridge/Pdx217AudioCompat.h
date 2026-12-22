// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <media/audiohal/DevicesFactoryHalInterface.h>
#include <system/audio_effect.h>

namespace android {
inline constexpr effect_uuid_t kPdx217Dap{
    0x9d4921da, 0x8225, 0x4f29, 0xaefa, {0x39, 0x53, 0x7a, 0x04, 0xbc, 0xaa}};
inline constexpr effect_uuid_t kPdx217Dnnr{
    0xfa3cce18, 0x254f, 0x4573, 0xbcec, {0x6b, 0xd2, 0x79, 0x47, 0x60, 0x34}};
void setPdx217AudioCapabilities(bool dap, bool dnnr);
sp<DevicesFactoryHalInterface> createPdx217AudioDevices(sp<DevicesFactoryHalInterface> base);
}
