// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217DapRoute"
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include <error/expected_utils.h>
#include <media/AidlConversionEffect.h>
#include <media/AidlConversionNdk.h>
#include <system/audio_effects/audio_effects_utils.h>
#include <utils/Log.h>
#include "EffectHalAidl.h"
#include "EffectsFactoryHalAidl.h"

namespace android {
namespace {
using ::aidl::android::hardware::audio::effect::IEffect;
using ::aidl::android::hardware::audio::effect::IFactory;
using ::aidl::android::hardware::audio::effect::Parameter;
using ::aidl::android::aidl_utils::statusTFromBinderStatus;
using ::android::effect::utils::EffectParamReader;

constexpr effect_uuid_t kDapUuid = {
    0x9d4921da, 0x8225, 0x4f29, 0xaefa, {0x39, 0x53, 0x7a, 0x04, 0xbc, 0xaa}
};

status_t setNativeRoute(const std::shared_ptr<IEffect>& effect, int32_t io) {
    // Use the same vendor extension encoding as the standard AIDL client.
    constexpr uint32_t kValueSize = sizeof(int32_t);
    static_assert(sizeof(effect_param_t) == 3 * sizeof(uint32_t));
    std::array<uint32_t, 5> data{0, kValueSize, kValueSize, 20,
                                 static_cast<uint32_t>(io)};
    EffectParamReader reader(*reinterpret_cast<effect_param_t*>(data.data()));
    Parameter parameter = VALUE_OR_RETURN_STATUS(
            ::aidl::android::legacy2aidl_EffectParameterReader_Parameter(reader));
    return statusTFromBinderStatus(effect->setParameter(parameter));
}

class RouteDispatcher {
public:
    RouteDispatcher() : mWorker([this] { run(); }) {}
    ~RouteDispatcher() {
        {
            std::lock_guard lock(mMutex);
            mStop = true;
        }
        mCondition.notify_one();
        mWorker.join();
    }

    void add(const std::shared_ptr<IEffect>& effect, int32_t io) {
        if (!effect || io <= 0) return;
        std::lock_guard lock(mMutex);
        purgeLocked();
        mEntries.push_back({effect, io, false});
        ALOGI("DAP registered io=%d", io);
    }

    void moved(int32_t source, int32_t destination) {
        if (source <= 0 || destination <= 0 || source == destination) return;
        size_t matches = 0;
        {
            std::lock_guard lock(mMutex);
            purgeLocked();
            for (auto& entry : mEntries) {
                if (entry.io == source) {
                    entry.io = destination;
                    entry.pending = true;
                    ++matches;
                }
            }
        }
        // No Binder operation runs while the policy manager holds its lock.
        if (matches) mCondition.notify_one();
        ALOGI("Move confirmed %d -> %d matching DAP instances=%zu",
                source, destination, matches);
    }

private:
    struct Entry {
        std::weak_ptr<IEffect> effect;
        int32_t io;
        bool pending;
    };

    void purgeLocked() {
        mEntries.erase(std::remove_if(mEntries.begin(), mEntries.end(),
                [](const Entry& entry) { return entry.effect.expired(); }), mEntries.end());
    }

    void run() {
        for (;;) {
            std::shared_ptr<IEffect> effect;
            int32_t io = 0;
            {
                std::unique_lock lock(mMutex);
                mCondition.wait(lock, [this] {
                    return mStop || std::any_of(mEntries.begin(), mEntries.end(),
                            [](const Entry& entry) { return entry.pending; });
                });
                if (mStop) return;
                purgeLocked();
                const auto next = std::find_if(mEntries.begin(), mEntries.end(),
                        [](const Entry& entry) { return entry.pending; });
                if (next == mEntries.end()) continue;
                effect = next->effect.lock();
                io = next->io;
                next->pending = false;
            }
            if (effect) {
                const status_t status = setNativeRoute(effect, io);
                ALOGI("Dolby parameter 20 io=%d status=%d", io, status);
            }
        }
    }

    std::mutex mMutex;
    std::condition_variable mCondition;
    std::vector<Entry> mEntries;
    bool mStop = false;
    std::thread mWorker;
};

RouteDispatcher& dispatcher() {
    static RouteDispatcher instance;
    return instance;
}

// Only the audited donor factory is wrapped; all other operations pass through.
class RouteFactory final : public EffectsFactoryHalInterface {
public:
    explicit RouteFactory(std::shared_ptr<IFactory> factory)
          : mFactory(sp<effect::EffectsFactoryHalAidl>::make(std::move(factory))) {}

    status_t queryNumberEffects(uint32_t* count) override {
        return mFactory->queryNumberEffects(count);
    }
    status_t getDescriptor(uint32_t index, effect_descriptor_t* desc) override {
        return mFactory->getDescriptor(index, desc);
    }
    status_t getDescriptor(const effect_uuid_t* uuid, effect_descriptor_t* desc) override {
        return mFactory->getDescriptor(uuid, desc);
    }
    status_t getDescriptors(const effect_uuid_t* type,
                            std::vector<effect_descriptor_t>* descs) override {
        return mFactory->getDescriptors(type, descs);
    }
    status_t createEffect(const effect_uuid_t* uuid, int32_t session, int32_t io,
                          int32_t device, sp<EffectHalInterface>* effect) override {
        const status_t result = mFactory->createEffect(uuid, session, io, device, effect);
        if (result == OK && effect && *effect && uuid
                && session == AUDIO_SESSION_OUTPUT_MIX && device == AUDIO_PORT_HANDLE_NONE
                && std::memcmp(uuid, &kDapUuid, sizeof(kDapUuid)) == 0) {
            // The audited AIDL factory constructs EffectHalAidl for this result.
            auto* aidlEffect = static_cast<android::effect::EffectHalAidl*>(effect->get());
            dispatcher().add(aidlEffect->getIEffect(), io);
        }
        return result;
    }
    status_t dumpEffects(int fd) override { return mFactory->dumpEffects(fd); }
    status_t allocateBuffer(size_t size, sp<EffectBufferHalInterface>* buffer) override {
        return mFactory->allocateBuffer(size, buffer);
    }
    status_t mirrorBuffer(void* external, size_t size,
                          sp<EffectBufferHalInterface>* buffer) override {
        return mFactory->mirrorBuffer(external, size, buffer);
    }
    detail::AudioHalVersionInfo getHalVersion() const override {
        return mFactory->getHalVersion();
    }
    std::shared_ptr<const effectsConfig::Processings> getProcessings() const override {
        return mFactory->getProcessings();
    }
    error::Result<size_t> getSkippedElements() const override {
        return mFactory->getSkippedElements();
    }

private:
    const sp<effect::EffectsFactoryHalAidl> mFactory;
};
} // namespace

void* createPdx217RoutingEffectsFactory(std::shared_ptr<IFactory> factory) {
    return static_cast<EffectsFactoryHalInterface*>(new RouteFactory(std::move(factory)));
}
} // namespace android

extern "C" __attribute__((visibility("default")))
void pdx217NotifyDapRoute(int32_t source, int32_t destination) {
    android::dispatcher().moved(source, destination);
}
