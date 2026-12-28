// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217AudioCompat"
#include "Pdx217AudioCompat.h"
#include "Pdx217DolbyState.h"
#include <media/audiohal/StreamHalInterface.h>
#include <utils/Log.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace android {
namespace {
struct Attached {
    const void* owner;
    wp<EffectHalInterface> effect;
    bool internalMic;
};
struct State {
    std::mutex lock;
    bool dap = false;
    Pdx217DolbyState dolby;
    bool dnnr = false;
    bool wind = false;
    std::vector<Attached> effects;
};
State& state() {
    static State s;
    return s;
}
bool isDnnr(const sp<EffectHalInterface>& effect) {
    effect_descriptor_t d{};
    return effect && effect->getDescriptor(&d) == OK &&
           std::memcmp(&d.uuid, &kPdx217Dnnr, sizeof(d.uuid)) == 0;
}
status_t applyWind(const sp<EffectHalInterface>& effect, bool enabled) {
    // The PRO-I DNNR effect uses parameter zero with a one-byte bypass value.
    uint32_t words[] = {0, 4, 1, 0, enabled ? 0u : 1u};
    int32_t reply = 0;
    uint32_t replySize = sizeof(reply);
    status_t result = effect->command(EFFECT_CMD_SET_PARAM, sizeof(words), words,
                                      &replySize, &reply);
    if (result == OK) result = replySize == sizeof(reply) ? reply : BAD_VALUE;
    ALOGI("DNNR enabled=%d command=%d", enabled, result);
    return result;
}
void detach(const void* owner, const EffectHalInterface* effect = nullptr) {
    auto& s = state();
    std::lock_guard guard(s.lock);
    s.effects.erase(std::remove_if(s.effects.begin(), s.effects.end(), [&](const Attached& e) {
        return e.owner == owner && (!effect || e.effect.unsafe_get() == effect);
    }), s.effects.end());
}
void attach(const void* owner, const sp<EffectHalInterface>& effect, bool internal) {
    auto& s = state();
    std::lock_guard guard(s.lock);
    if (std::any_of(s.effects.begin(), s.effects.end(), [&](const Attached& e) {
        return e.owner == owner && e.effect.unsafe_get() == effect.get();
    })) return;
    s.effects.push_back({owner, wp<EffectHalInterface>(effect), internal});
    applyWind(effect, s.wind && internal);
}
status_t setWind(bool enabled) {
    auto& s = state();
    std::lock_guard guard(s.lock);
    if (!s.dnnr) return INVALID_OPERATION;
    status_t result = OK;
    for (const auto& e : s.effects) {
        auto effect = e.effect.promote();
        if (!effect) continue;
        auto r = applyWind(effect, enabled && e.internalMic);
        if (r != OK) result = r;
    }
    if (result != OK) {
        // Restore the preceding setting if one of the attached engines rejected the update.
        for (const auto& e : s.effects) {
            auto effect = e.effect.promote();
            if (effect) applyWind(effect, s.wind && e.internalMic);
        }
    } else {
        s.wind = enabled;
    }
    ALOGI("Wind reduction requested=%d status=%d active=%zu", enabled, result, s.effects.size());
    return result;
}
std::vector<std::string> split(std::string_view text) {
    std::vector<std::string> parts;
    while (!text.empty()) {
        auto pos = text.find(';');
        auto token = text.substr(0, pos);
        if (!token.empty()) parts.emplace_back(token);
        if (pos == std::string_view::npos) break;
        text.remove_prefix(pos + 1);
    }
    return parts;
}
void append(std::string& str, std::string_view part) {
    if (part.empty()) return;
    if (!str.empty() && str.back() != ';') str += ';';
    str.append(part);
}
std::string_view keyOf(std::string_view part) {
    return part.substr(0, part.find('='));
}
bool windKey(std::string_view key) {
    return key == "wind_nr_enabled" || key == "somc-wnr-setting";
}
bool queryKey(std::string_view key) {
    return Pdx217DolbyState::queryKey(key) || key == "pdx217_dap_available" ||
            key == "wind_nr_supported" || windKey(key);
}

class Input final : public StreamInHalInterface {
public:
    Input(sp<StreamInHalInterface> base, bool internal)
        : mBase(std::move(base)), mInternal(internal) {}
    ~Input() override { detach(this); }
    status_t close() override {
        detach(this);
        return mBase->close();
    }
    status_t addEffect(sp<EffectHalInterface> effect) override {
        auto result = mBase->addEffect(effect);
        if (result == OK && isDnnr(effect)) attach(this, effect, mInternal);
        return result;
    }
    status_t removeEffect(sp<EffectHalInterface> effect) override {
        auto result = mBase->removeEffect(effect);
        if (result == OK) detach(this, effect.get());
        return result;
    }
    status_t getBufferSize(size_t *size) override {
        return mBase->getBufferSize(size);
    }
    status_t getAudioProperties(audio_config_base_t *configBase) override {
        return mBase->getAudioProperties(configBase);
    }
    status_t setParameters(const String8& kvPairs) override {
        return mBase->setParameters(kvPairs);
    }
    status_t getParameters(const String8& keys, String8 *values) override {
        return mBase->getParameters(keys, values);
    }
    status_t getFrameSize(size_t *size) override {
        return mBase->getFrameSize(size);
    }
    status_t standby() override {
        return mBase->standby();
    }
    status_t dump(int fd, const Vector<String16>& args) override {
        return mBase->dump(fd, args);
    }
    status_t start() override {
        return mBase->start();
    }
    status_t stop() override {
        return mBase->stop();
    }
    status_t createMmapBuffer(int32_t minSizeFrames, struct audio_mmap_buffer_info *info) override {
        return mBase->createMmapBuffer(minSizeFrames, info);
    }
    status_t getMmapPosition(struct audio_mmap_position *position) override {
        return mBase->getMmapPosition(position);
    }
    status_t setHalThreadPriority(int priority) override {
        return mBase->setHalThreadPriority(priority);
    }
    status_t legacyCreateAudioPatch(const struct audio_port_config& port, std::optional<audio_source_t> source, audio_devices_t type) override {
        return mBase->legacyCreateAudioPatch(port, source, type);
    }
    status_t legacyReleaseAudioPatch() override {
        return mBase->legacyReleaseAudioPatch();
    }
    status_t setGain(float gain) override {
        return mBase->setGain(gain);
    }
    status_t read(void *buffer, size_t bytes, size_t *read) override {
        return mBase->read(buffer, bytes, read);
    }
    status_t getInputFramesLost(uint32_t *framesLost) override {
        return mBase->getInputFramesLost(framesLost);
    }
    status_t getCapturePosition(int64_t *frames, int64_t *time) override {
        return mBase->getCapturePosition(frames, time);
    }
    status_t getActiveMicrophones(std::vector<media::MicrophoneInfoFw> *microphones) override {
        return mBase->getActiveMicrophones(microphones);
    }
    status_t setPreferredMicrophoneDirection(audio_microphone_direction_t direction) override {
        return mBase->setPreferredMicrophoneDirection(direction);
    }
    status_t setPreferredMicrophoneFieldDimension(float zoom) override {
        return mBase->setPreferredMicrophoneFieldDimension(zoom);
    }
    status_t updateSinkMetadata(const SinkMetadata& sinkMetadata) override {
        return mBase->updateSinkMetadata(sinkMetadata);
    }
private:
    const sp<StreamInHalInterface> mBase;
    const bool mInternal;
};

class Primary final : public DeviceHalInterface {
public:
    explicit Primary(sp<DeviceHalInterface> base) : mBase(std::move(base)) {}
    status_t getParameters(const String8& keys, String8* values) override {
        if (!values) return BAD_VALUE;
        std::string normal, local;
        const auto requested = split(keys.c_str());
        if (std::none_of(requested.begin(), requested.end(), [](const auto& p) {
            return queryKey(keyOf(p));
        })) return mBase->getParameters(keys, values);
        auto& s = state();
        {
            std::lock_guard guard(s.lock);
            for (const auto& part : requested) {
                auto key = keyOf(part);
                if (!queryKey(key)) append(normal, part);
                else if (key == "pdx217_dap_available") {
                    append(local, s.dap ? "pdx217_dap_available=1"
                                        : "pdx217_dap_available=0");
                } else if (Pdx217DolbyState::queryKey(key)) {
                    append(local, s.dolby.query(key, s.dap));
                } else if (key == "wind_nr_supported") {
                    append(local, s.dnnr ? "wind_nr_supported=1" : "wind_nr_supported=0");
                } else if (s.dnnr) {
                    append(local, std::string(key) + (s.wind ? "=1" : "=0"));
                }
            }
        }
        if (!normal.empty()) {
            auto r = mBase->getParameters(String8(normal.c_str()), values);
            if (local.empty()) return r;
            if (r == OK) {
                std::string merged(values->c_str());
                append(merged, local);
                local = std::move(merged);
            }
        } else if (local.empty()) {
            *values = String8();
            return OK;
        }
        *values = String8(local.c_str());
        return OK;
    }
    status_t setParameters(const String8& kvPairs) override {
        std::string normal;
        std::optional<bool> wind;
        for (const auto& part : split(kvPairs.c_str())) {
            if (!windKey(keyOf(part))) {
                append(normal, part);
                continue;
            }
            auto pos = part.find('=');
            if (pos == std::string::npos) return BAD_VALUE;
            auto value = part.substr(pos + 1);
            if (value != "0" && value != "1") return BAD_VALUE;
            bool next = value == "1";
            if (wind && *wind != next) return BAD_VALUE;
            wind = next;
        }
        // Sony state is metadata; retain the existing hardware parameter forwarding.
        {
            auto& s = state();
            std::lock_guard guard(s.lock);
            bool changed = false;
            for (const auto& part : split(normal)) {
                const auto pos = part.find('=');
                if (pos != std::string::npos) {
                    const std::string_view pair(part);
                    changed |= s.dolby.update(pair.substr(0, pos), pair.substr(pos + 1));
                }
            }
            if (changed) {
                ALOGV("Pdx217DolbyState ds=%d gameEq=%d spatial=%d priority=%d profile=%d",
                      s.dolby.dsEnabled, s.dolby.gameEq, s.dolby.spatialContents,
                      s.dolby.prioritized(), s.dolby.profile);
            }
        }
        if (!wind) return mBase->setParameters(kvPairs);
        if (!normal.empty()) {
            auto r = mBase->setParameters(String8(normal.c_str()));
            if (r != OK) return r;
        }
        return setWind(*wind);
    }
    status_t openInputStream(audio_io_handle_t handle, audio_devices_t devices,
            struct audio_config* config, audio_input_flags_t flags, const char* address,
            audio_source_t source, audio_devices_t outputDevice, const char* outputDeviceAddress,
            sp<StreamInHalInterface>* inStream, int32_t mixPortHalId) override {
        auto result = mBase->openInputStream(handle, devices, config, flags, address, source,
                                            outputDevice, outputDeviceAddress, inStream, mixPortHalId);
        if (result == OK && inStream && *inStream &&
            (source == AUDIO_SOURCE_MIC || source == AUDIO_SOURCE_CAMCORDER)) {
            const bool internal = devices == AUDIO_DEVICE_IN_BUILTIN_MIC ||
                                  devices == AUDIO_DEVICE_IN_BACK_MIC;
            *inStream = sp<Input>::make(*inStream, internal);
        }
        return result;
    }
    status_t getAudioPorts(std::vector<media::audio::common::AudioPort> *ports) override {
        return mBase->getAudioPorts(ports);
    }
    status_t getAudioRoutes(std::vector<media::AudioRoute> *routes) override {
        return mBase->getAudioRoutes(routes);
    }
    status_t getSupportedModes(std::vector<media::audio::common::AudioMode> *modes) override {
        return mBase->getSupportedModes(modes);
    }
    status_t getSupportedDevices(uint32_t *devices) override {
        return mBase->getSupportedDevices(devices);
    }
    status_t initCheck() override {
        return mBase->initCheck();
    }
    status_t setVoiceVolume(float volume) override {
        return mBase->setVoiceVolume(volume);
    }
    status_t setMasterVolume(float volume) override {
        return mBase->setMasterVolume(volume);
    }
    status_t getMasterVolume(float *volume) override {
        return mBase->getMasterVolume(volume);
    }
    status_t setMode(audio_mode_t mode) override {
        return mBase->setMode(mode);
    }
    status_t setMicMute(bool state) override {
        return mBase->setMicMute(state);
    }
    status_t getMicMute(bool *state) override {
        return mBase->getMicMute(state);
    }
    status_t setMasterMute(bool state) override {
        return mBase->setMasterMute(state);
    }
    status_t getMasterMute(bool *state) override {
        return mBase->getMasterMute(state);
    }
    status_t getInputBufferSize(struct audio_config *config, size_t *size) override {
        return mBase->getInputBufferSize(config, size);
    }
    status_t openOutputStream(audio_io_handle_t handle, audio_devices_t deviceType, audio_output_flags_t flags, struct audio_config *config, const char *address, sp<StreamOutHalInterface> *outStream, const std::vector<playback_track_metadata_v7_t>& sourceMetadata, int32_t mixPortHalId) override {
        return mBase->openOutputStream(handle, deviceType, flags, config, address, outStream, sourceMetadata, mixPortHalId);
    }
    status_t supportsAudioPatches(bool *supportsPatches) override {
        return mBase->supportsAudioPatches(supportsPatches);
    }
    status_t createAudioPatch(unsigned int num_sources, const struct audio_port_config *sources, unsigned int num_sinks, const struct audio_port_config *sinks, audio_patch_handle_t *patch) override {
        return mBase->createAudioPatch(num_sources, sources, num_sinks, sinks, patch);
    }
    status_t releaseAudioPatch(audio_patch_handle_t patch) override {
        return mBase->releaseAudioPatch(patch);
    }
    status_t getAudioPort(struct audio_port* port) override {
        return mBase->getAudioPort(port);
    }
    status_t getAudioPort(struct audio_port_v7 *port) override {
        return mBase->getAudioPort(port);
    }
    status_t setAudioPortConfig(const struct audio_port_config *config) override {
        return mBase->setAudioPortConfig(config);
    }
    status_t getMicrophones(std::vector<audio_microphone_characteristic_t>* microphones) override {
        return mBase->getMicrophones(microphones);
    }
    status_t addDeviceEffect(const struct audio_port_config *device, sp<EffectHalInterface> effect) override {
        return mBase->addDeviceEffect(device, effect);
    }
    status_t removeDeviceEffect(const struct audio_port_config *device, sp<EffectHalInterface> effect) override {
        return mBase->removeDeviceEffect(device, effect);
    }
    status_t getMmapPolicyInfos(media::audio::common::AudioMMapPolicyType policyType, std::vector<media::audio::common::AudioMMapPolicyInfo> *policyInfos) override {
        return mBase->getMmapPolicyInfos(policyType, policyInfos);
    }
    int32_t getAAudioMixerBurstCount() override {
        return mBase->getAAudioMixerBurstCount();
    }
    int32_t getAAudioHardwareBurstMinUsec() override {
        return mBase->getAAudioHardwareBurstMinUsec();
    }
    status_t supportsBluetoothVariableLatency(bool* supports) override {
        return mBase->supportsBluetoothVariableLatency(supports);
    }
    status_t setConnectedState(const struct audio_port_v7* port, bool connected) override {
        return mBase->setConnectedState(port, connected);
    }
    status_t setSimulateDeviceConnections(bool enabled) override {
        return mBase->setSimulateDeviceConnections(enabled);
    }
    error::Result<audio_hw_sync_t> getHwAvSync() override {
        return mBase->getHwAvSync();
    }
    status_t dump(int fd, const Vector<String16>& args) override {
        return mBase->dump(fd, args);
    }
    status_t getSoundDoseInterface(const std::string& module, ::ndk::SpAIBinder* soundDoseBinder) override {
        return mBase->getSoundDoseInterface(module, soundDoseBinder);
    }
    status_t prepareToDisconnectExternalDevice(const struct audio_port_v7* port) override {
        return mBase->prepareToDisconnectExternalDevice(port);
    }
    status_t getAudioMixPort(const struct audio_port_v7* devicePort, struct audio_port_v7* mixPort, int32_t mixPortHalId) override {
        return mBase->getAudioMixPort(devicePort, mixPort, mixPortHalId);
    }
    status_t getFlushFromFrameSupport(const media::audio::common::AudioPortConfig& config, media::audio::common::FlushFromFrameSupport* support) const override {
        return mBase->getFlushFromFrameSupport(config, support);
    }
private:
    const sp<DeviceHalInterface> mBase;
};

class Devices final : public DevicesFactoryHalInterface {
public:
    explicit Devices(sp<DevicesFactoryHalInterface> base) : mBase(std::move(base)) {}
    status_t openDevice(const char* name, sp<DeviceHalInterface>* device) override {
        auto result = mBase->openDevice(name, device);
        if (result == OK && name && std::strcmp(name, "primary") == 0 && device && *device) {
            *device = sp<Primary>::make(*device);
            ALOGI("Primary HIDL parameter bridge active");
        }
        return result;
    }
    status_t getDeviceNames(std::vector<std::string> *names) override {
        return mBase->getDeviceNames(names);
    }
    status_t setCallbackOnce(sp<DevicesFactoryHalCallback> callback) override {
        return mBase->setCallbackOnce(callback);
    }
    android::detail::AudioHalVersionInfo getHalVersion() const override {
        return mBase->getHalVersion();
    }
    status_t getSurroundSoundConfig(media::SurroundSoundConfig *config) override {
        return mBase->getSurroundSoundConfig(config);
    }
    status_t getEngineConfig(media::audio::common::AudioHalEngineConfig *config) override {
        return mBase->getEngineConfig(config);
    }
private:
    const sp<DevicesFactoryHalInterface> mBase;
};
}

void setPdx217AudioCapabilities(bool dap, bool dnnr) {
    auto& s = state();
    std::lock_guard guard(s.lock);
    s.dap = dap;
    s.dnnr = dnnr;
    ALOGI("Registered capabilities DAP=%d DNNR=%d", dap, dnnr);
}
sp<DevicesFactoryHalInterface> createPdx217AudioDevices(sp<DevicesFactoryHalInterface> base) {
    if (!base || !base->getHalVersion().isHidl()) return base;
    return sp<Devices>::make(std::move(base));
}
}
