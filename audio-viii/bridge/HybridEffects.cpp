// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217HybridEffects"
#include <algorithm>
#include <cstdio>
#include <memory>
#include <iterator>
#include <cstring>
#include <utility>
#include <system/audio.h>
#include <dlfcn.h>
#include <media/audiohal/EffectsFactoryHalInterface.h>
#include "Pdx217AudioCompat.h"
#include "Pdx217DapTrace.h"
#include <utils/Log.h>

namespace android {
namespace {
using Factory = EffectsFactoryHalInterface;
bool equalUuid(const effect_uuid_t& a, const effect_uuid_t& b) {
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}
bool softwareEffect(const effect_descriptor_t& d) {
    const auto type = d.flags & EFFECT_FLAG_TYPE_MASK;
    // AIDL effect objects cannot be attached to a HIDL stream or device.
    return (type == EFFECT_FLAG_TYPE_INSERT || type == EFFECT_FLAG_TYPE_AUXILIARY ||
            type == EFFECT_FLAG_TYPE_REPLACE) &&
           !(d.flags & EFFECT_FLAG_HW_ACC_MASK) && !(d.flags & EFFECT_FLAG_OFFLOAD_MASK);
}

// Preserve the original VIII associations without altering PRO-I's HIDL configuration.
struct DvlListener {
    audio_stream_type_t stream;
    effect_uuid_t uuid;
    const char* name;
};
constexpr DvlListener kDvlListeners[] = {
    {AUDIO_STREAM_MUSIC, {0x40f66c8b, 0x5aa5, 0x4345, 0x8919, {0x53, 0xec, 0x43, 0x1a, 0xaa, 0x98}}, "dlb_music_listener"},
    {AUDIO_STREAM_RING, {0x21d14087, 0x558a, 0x4f21, 0x94a9, {0x50, 0x02, 0xdc, 0xe6, 0x4b, 0xce}}, "dlb_ring_listener"},
    {AUDIO_STREAM_ALARM, {0x6aff229c, 0x30c6, 0x4cc8, 0x9957, {0xdb, 0xfe, 0x5c, 0x1b, 0xd7, 0xf6}}, "dlb_alarm_listener"},
    {AUDIO_STREAM_NOTIFICATION, {0x1f0091e3, 0x6ad8, 0x40fe, 0x9b09, {0x59, 0x48, 0xf9, 0xa2, 0x6e, 0x7e}}, "dlb_notification_listener"},
};

struct Entry {
    effect_descriptor_t descriptor;
    sp<Factory> factory;
};

class HybridEffects final : public Factory {
public:
    HybridEffects(sp<Factory> core, sp<Factory> sony) : mCore(std::move(core)) {
        append(sony, true);
        append(mCore, false);
        const auto dap = find(kPdx217Dap);
        const auto dnnr = find(kPdx217Dnnr);
        setPdx217AudioCapabilities(dap != mEntries.end() && dap->factory == sony,
                                   dnnr != mEntries.end() && dnnr->factory == mCore);
        ALOGI("Hybrid effect count=%zu", mEntries.size());
    }

    status_t queryNumberEffects(uint32_t* count) override {
        if (!count) return BAD_VALUE;
        *count = static_cast<uint32_t>(mEntries.size());
        return OK;
    }
    status_t getDescriptor(uint32_t index, effect_descriptor_t* desc) override {
        if (!desc || index >= mEntries.size()) return BAD_VALUE;
        *desc = mEntries[index].descriptor;
        return OK;
    }
    status_t getDescriptor(const effect_uuid_t* uuid, effect_descriptor_t* desc) override {
        if (!uuid || !desc) return BAD_VALUE;
        const auto it = find(*uuid);
        if (it == mEntries.end()) return NAME_NOT_FOUND;
        *desc = it->descriptor;
        return OK;
    }
    status_t getDescriptors(const effect_uuid_t* type,
                            std::vector<effect_descriptor_t>* descs) override {
        if (!type || !descs) return BAD_VALUE;
        const size_t before = descs->size();
        for (const auto& e : mEntries) {
            if (equalUuid(*type, e.descriptor.type)) descs->push_back(e.descriptor);
        }
        return descs->size() > before ? OK : NAME_NOT_FOUND;
    }
    status_t createEffect(const effect_uuid_t* uuid, int32_t session, int32_t io,
                          int32_t device, sp<EffectHalInterface>* effect) override {
        if (!uuid || !effect) return BAD_VALUE;
        const auto it = find(*uuid);
        if (it == mEntries.end()) return NAME_NOT_FOUND;
        // Reject attachment of a software AIDL object to a legacy hardware device.
        if (it->factory != mCore && device != AUDIO_PORT_HANDLE_NONE) return BAD_VALUE;
        const auto result = it->factory->createEffect(uuid, session, io, device, effect);
        if (it->factory != mCore &&
            (equalUuid(*uuid, kPdx217Dap) ||
             std::any_of(std::begin(kDvlListeners), std::end(kDvlListeners),
                         [&](const auto& listener) { return equalUuid(*uuid, listener.uuid); }))) {
            ALOGI("Dolby create: %.64s session=%d io=%d status=%d",
                  it->descriptor.name, session, io, result);
        }
        if (result == OK && *effect && it->factory != mCore && session == 0
                && equalUuid(*uuid, kPdx217Dap)) {
            *effect = sp<Pdx217DapTrace>::make(*effect);
        }
        return result;
    }
    status_t dumpEffects(int fd) override {
        const auto result = mCore->dumpEffects(fd);
        // Expose registration independently of boot log retention.
        for (const auto& listener : kDvlListeners) {
            const auto entry = find(listener.uuid);
            if (entry == mEntries.end() || entry->factory == mCore) {
                dprintf(fd, "Pdx217DvlRegistry %s unavailable\n", listener.name);
            } else {
                dprintf(fd, "Pdx217DvlRegistry %s registered flags=%#x name=%.64s\n",
                        listener.name, entry->descriptor.flags, entry->descriptor.name);
            }
        }
        return result;
    }
    status_t allocateBuffer(size_t size, sp<EffectBufferHalInterface>* buffer) override {
        return mCore->allocateBuffer(size, buffer);
    }
    status_t mirrorBuffer(void* external, size_t size,
                          sp<EffectBufferHalInterface>* buffer) override {
        return mCore->mirrorBuffer(external, size, buffer);
    }
    detail::AudioHalVersionInfo getHalVersion() const override {
        return mCore->getHalVersion();
    }
    std::shared_ptr<const effectsConfig::Processings> getProcessings() const override {
        auto base = mCore->getProcessings();
        if (!base) return base;
        auto merged = std::make_shared<effectsConfig::Processings>(*base);
        for (const auto& listener : kDvlListeners) {
            const auto entry = find(listener.uuid);
            if (entry == mEntries.end() || entry->factory == mCore) {
                ALOGW("DVL not available: %s", listener.name);
                continue;
            }
            effectsConfig::Effect effect{.name = listener.name, .isProxy = false};
            static_cast<effectsConfig::EffectImpl&>(effect).uuid = listener.uuid;
            auto ptr = std::make_shared<const effectsConfig::Effect>(effect);
            auto current = std::find_if(merged->postprocess.begin(), merged->postprocess.end(),
                [&](const auto& stream) { return stream.type == listener.stream; });
            if (current == merged->postprocess.end()) {
                merged->postprocess.emplace_back(effectsConfig::OutputStream{
                    .type = listener.stream, .effects = {ptr}});
            } else {
                const auto duplicate = std::find_if(current->effects.begin(), current->effects.end(),
                    [&](const auto& item) {
                        return item && !item->isProxy &&
                            equalUuid(item->uuid, listener.uuid);
                    });
                if (duplicate == current->effects.end()) current->effects.push_back(ptr);
            }
            ALOGI("DVL attached to stream %d: %s", static_cast<int>(listener.stream), listener.name);
        }
        return merged;
    }
    error::Result<size_t> getSkippedElements() const override {
        return mCore->getSkippedElements();
    }
private:
    using List = std::vector<Entry>;
    List::const_iterator find(const effect_uuid_t& uuid) const {
        return std::find_if(mEntries.begin(), mEntries.end(),
                           [&](const Entry& entry) { return equalUuid(uuid, entry.descriptor.uuid); });
    }
    void append(const sp<Factory>& factory, bool sony) {
        if (!factory) return;
        uint32_t count = 0;
        if (factory->queryNumberEffects(&count) != OK || count > 4096) return;
        for (uint32_t i = 0; i < count; ++i) {
            effect_descriptor_t d{};
            if (factory->getDescriptor(i, &d) != OK) continue;
            // Allow the verified control-only listeners even when marked offload-capable.
            const auto volume = d.flags & EFFECT_FLAG_VOLUME_MASK;
            const bool dvl = sony &&
                std::any_of(std::begin(kDvlListeners), std::end(kDvlListeners),
                    [&](const auto& listener) { return equalUuid(d.uuid, listener.uuid); }) &&
                (d.flags & EFFECT_FLAG_TYPE_MASK) == EFFECT_FLAG_TYPE_INSERT &&
                (d.flags & EFFECT_FLAG_NO_PROCESS_MASK) == EFFECT_FLAG_NO_PROCESS &&
                !(d.flags & EFFECT_FLAG_HW_ACC_MASK) &&
                (volume == EFFECT_FLAG_VOLUME_IND || volume == EFFECT_FLAG_VOLUME_MONITOR);
            if (sony && !dvl && !softwareEffect(d)) {
                ALOGW("Excluded device/offload effect: %.64s flags=%#x", d.name, d.flags);
                continue;
            }
            if (find(d.uuid) != mEntries.end()) continue;
            // Preserve QCOM gain calibration while keeping the VIII global DAP active.
            if (sony && equalUuid(d.uuid, kPdx217Dap)) {
                d.flags |= EFFECT_FLAG_NOT_ELIGIBLE_SUSPEND;
                ALOGI("VIII DAP: exempt from session effect suspension, flags=%#x", d.flags);
            }
            mEntries.push_back({d, factory});
            if (sony) ALOGI("VIII software effect: %.64s", d.name);
        }
    }
    const sp<Factory> mCore;
    List mEntries;
};
} // namespace

sp<EffectsFactoryHalInterface> createPdx217HybridEffects(sp<EffectsFactoryHalInterface> hidl) {
    if (!hidl || !hidl->getHalVersion().isHidl()) return hidl;
    effect_descriptor_t dnnr{};
    setPdx217AudioCapabilities(false, hidl->getDescriptor(&kPdx217Dnnr, &dnnr) == OK);
    static void* const lib = dlopen("libpdx217_viii_audio_client.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        ALOGE("Private AIDL client unavailable: %s", dlerror());
        return hidl;
    }
    using EntryPoint = void* (*)();
    const auto entry = reinterpret_cast<EntryPoint>(dlsym(lib, "createPdx217ViiiEffectsFactory"));
    if (!entry) return hidl;
    sp<EffectsFactoryHalInterface> sony{static_cast<EffectsFactoryHalInterface*>(entry())};
    if (!sony) {
        ALOGE("VIII effect worker unavailable; retaining HIDL effects");
        return hidl;
    }
    return sp<HybridEffects>::make(std::move(hidl), std::move(sony));
}
} // namespace android
