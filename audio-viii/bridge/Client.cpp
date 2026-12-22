// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217ViiiEffectClient"
#include <android/binder_manager.h>
#include <chrono>
#include <thread>
#include <utils/Log.h>
#include "EffectsFactoryHalAidl.h"

namespace android {
void* createPdx217RoutingEffectsFactory(
        std::shared_ptr<::aidl::android::hardware::audio::effect::IFactory> factory);
}


extern "C" __attribute__((visibility("default"))) void* createPdx217ViiiEffectsFactory() {
    using aidl::android::hardware::audio::effect::IFactory;
    constexpr auto service = "android.hardware.audio.effect.IFactory/pdx217_viii";
    // The hardware HIDL factory remains available if the donor worker cannot start.
    for (unsigned i = 0; i < 50; ++i) {
        auto factory = IFactory::fromBinder(ndk::SpAIBinder(AServiceManager_checkService(service)));
        if (factory) {
            return android::createPdx217RoutingEffectsFactory(std::move(factory));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ALOGE("VIII effect factory not available");
    return nullptr;
}
