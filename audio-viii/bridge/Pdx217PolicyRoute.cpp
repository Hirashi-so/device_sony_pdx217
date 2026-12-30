// Copyright (C) 2009 The Android Open Source Project
// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217DapPolicy"
#include "Pdx217StockPolicyManager.h"
#include <AudioPolicyConfig.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>
#include <utility>
#include <utils/Log.h>

extern "C" void pdx217UpdateDapActivity(const int32_t* outputs, const int8_t* bypass,
                                        const uint32_t* trackFlags, size_t count, int32_t source, int32_t destination);

namespace android {
namespace {
class Pdx217PolicyClient final : public AudioPolicyClientInterface {
public:
    explicit Pdx217PolicyClient(AudioPolicyClientInterface* client) : mClient(client) {}

    void setActivityPublisher(std::function<void(int32_t, int32_t)> publisher) {
        mPublish = std::move(publisher);
    }

    status_t getAudioPolicyConfig(media::AudioPolicyConfig *config) override {
        return mClient->getAudioPolicyConfig(config);
    }

    audio_module_handle_t loadHwModule(const char *name) override {
        return mClient->loadHwModule(name);
    }

    status_t openOutput(audio_module_handle_t module, audio_io_handle_t *output, audio_config_t *halConfig, audio_config_base_t *mixerConfig, const sp<DeviceDescriptorBase>& device, uint32_t *latencyMs, audio_output_flags_t *flags, audio_attributes_t attributes, int32_t mixPortHalId) override {
        return mClient->openOutput(module, output, halConfig, mixerConfig, device, latencyMs, flags, attributes, mixPortHalId);
    }

    audio_io_handle_t openDuplicateOutput(audio_io_handle_t output1, audio_io_handle_t output2) override {
        return mClient->openDuplicateOutput(output1, output2);
    }

    status_t closeOutput(audio_io_handle_t output) override {
        return mClient->closeOutput(output);
    }

    status_t suspendOutput(audio_io_handle_t output) override {
        return mClient->suspendOutput(output);
    }

    status_t restoreOutput(audio_io_handle_t output) override {
        return mClient->restoreOutput(output);
    }

    audio_io_handle_t openInput(audio_module_handle_t module, audio_io_handle_t *input, audio_config_t *config, audio_devices_t *devices, const String8& address, audio_source_t source, audio_input_flags_t flags, int32_t mixPortHalId) override {
        return mClient->openInput(module, input, config, devices, address, source, flags, mixPortHalId);
    }

    status_t closeInput(audio_io_handle_t input) override {
        return mClient->closeInput(input);
    }

    status_t setPortsVolume(const std::vector<audio_port_handle_t> &ports, float volume, bool muted, audio_io_handle_t output, int delayMs) override {
        return mClient->setPortsVolume(ports, volume, muted, output, delayMs);
    }

    void setParameters(audio_io_handle_t ioHandle, const String8& keyValuePairs, int delayMs) override {
        return mClient->setParameters(ioHandle, keyValuePairs, delayMs);
    }

    String8 getParameters(audio_io_handle_t ioHandle, const String8& keys) override {
        return mClient->getParameters(ioHandle, keys);
    }

    status_t setVoiceVolume(float volume, int delayMs) override {
        return mClient->setVoiceVolume(volume, delayMs);
    }

    status_t moveEffects(audio_session_t session, audio_io_handle_t srcOutput, audio_io_handle_t dstOutput) override {
        const status_t result = mClient->moveEffects(session, srcOutput, dstOutput);
        if (result == OK && session == AUDIO_SESSION_OUTPUT_MIX
                && dstOutput > 0 && srcOutput != dstOutput) {
            if (mPublish) mPublish(srcOutput, dstOutput);
        }
        return result;
    }

    void setEffectSuspended(int effectId, audio_session_t sessionId, bool suspended) override {
        return mClient->setEffectSuspended(effectId, sessionId, suspended);
    }

    status_t createAudioPatch(const struct audio_patch *patch, audio_patch_handle_t *handle, int delayMs) override {
        return mClient->createAudioPatch(patch, handle, delayMs);
    }

    status_t releaseAudioPatch(audio_patch_handle_t handle, int delayMs) override {
        return mClient->releaseAudioPatch(handle, delayMs);
    }

    status_t setAudioPortConfig(const struct audio_port_config *config, int delayMs) override {
        return mClient->setAudioPortConfig(config, delayMs);
    }

    void onAudioPortListUpdate() override {
        return mClient->onAudioPortListUpdate();
    }

    void onAudioPatchListUpdate() override {
        return mClient->onAudioPatchListUpdate();
    }

    void onDynamicPolicyMixStateUpdate(String8 regId, int32_t state) override {
        return mClient->onDynamicPolicyMixStateUpdate(std::move(regId), state);
    }

    void onRecordingConfigurationUpdate(int event, const record_client_info_t *clientInfo, const audio_config_base_t *clientConfig, std::vector<effect_descriptor_t> clientEffects, const audio_config_base_t *deviceConfig, std::vector<effect_descriptor_t> effects, audio_patch_handle_t patchHandle, audio_source_t source) override {
        return mClient->onRecordingConfigurationUpdate(event, clientInfo, clientConfig, std::move(clientEffects), deviceConfig, std::move(effects), patchHandle, source);
    }

    void onAudioVolumeGroupChanged(volume_group_t group, int flags) override {
        return mClient->onAudioVolumeGroupChanged(group, flags);
    }

    void onRoutingUpdated() override {
        mClient->onRoutingUpdated();
        if (mPublish) mPublish(0, 0);
    }

    void onVolumeRangeInitRequest() override {
        return mClient->onVolumeRangeInitRequest();
    }

    audio_unique_id_t newAudioUniqueId(audio_unique_id_use_t use) override {
        return mClient->newAudioUniqueId(use);
    }

    void setSoundTriggerCaptureState(bool active) override {
        return mClient->setSoundTriggerCaptureState(active);
    }

    status_t getAudioPort(struct audio_port_v7 *port) override {
        return mClient->getAudioPort(port);
    }

    status_t updateSecondaryOutputs( const TrackSecondaryOutputsMap& trackSecondaryOutputs) override {
        return mClient->updateSecondaryOutputs(trackSecondaryOutputs);
    }

    status_t setDeviceConnectedState( const struct audio_port_v7 *port, media::DeviceConnectedState state) override {
        return mClient->setDeviceConnectedState(port, state);
    }

    status_t invalidateTracks(const std::vector<audio_port_handle_t>& portIds) override {
        return mClient->invalidateTracks(portIds);
    }

    status_t getAudioMixPort(const struct audio_port_v7 *devicePort, struct audio_port_v7 *port, int32_t mixPortHalId) override {
        return mClient->getAudioMixPort(devicePort, port, mixPortHalId);
    }

    status_t setTracksInternalMute( const std::vector<media::TrackInternalMuteInfo>& tracksInternalMute) override {
        return mClient->setTracksInternalMute(tracksInternalMute);
    }

    status_t getMmapPolicyInfos( media::audio::common::AudioMMapPolicyType policyType, std::vector<media::audio::common::AudioMMapPolicyInfo> *policyInfos) override {
        return mClient->getMmapPolicyInfos(policyType, policyInfos);
    }

    error::BinderResult<bool> checkPermissionForInput(const AttributionSourceState& attr, const PermissionReqs& req) override {
        return mClient->checkPermissionForInput(attr, req);
    }

    status_t getFlushFromFrameSupport( audio_module_handle_t module, const media::audio::common::AudioPortConfig& config, media::audio::common::FlushFromFrameSupport* support) const override {
        return mClient->getFlushFromFrameSupport(module, config, support);
    }

private:
    AudioPolicyClientInterface* const mClient;
    std::function<void(int32_t, int32_t)> mPublish;
};

// Use the existing policy track lifecycle instead of guessing activity from PCM.
class Pdx217AudioPolicyManager final : public Pdx217StockPolicyManager {
public:
    using Pdx217StockPolicyManager::Pdx217StockPolicyManager;

    status_t startOutput(audio_port_handle_t portId, float* volume, bool* muted) override {
        const auto status = Pdx217StockPolicyManager::startOutput(portId, volume, muted);
        publishActivity();
        return status;
    }

    status_t stopOutput(audio_port_handle_t portId) override {
        const auto status = Pdx217StockPolicyManager::stopOutput(portId);
        publishActivity();
        return status;
    }

    bool releaseOutput(audio_port_handle_t portId) override {
        const auto result = Pdx217StockPolicyManager::releaseOutput(portId);
        publishActivity();
        return result;
    }

    void publishActivity(int32_t source = 0, int32_t destination = 0) const {
        std::vector<int32_t> handles;
        std::vector<int8_t> bypass;
        std::vector<uint32_t> trackFlags;
        const auto& outputs = getOutputs();
        for (size_t i = 0; i < outputs.size(); ++i) {
            const auto output = outputs.valueAt(i);
            if (!output || output->mIoHandle <= 0) continue;
            bool media = false;
            bool nonMedia = false;
            uint32_t mediaFlags = 0;
            for (const auto& client : output->getActiveClients()) {
                if (!client) continue;
                const auto stream = client->stream();
                if (stream == AUDIO_STREAM_MUSIC) {
                    media = true;
                    mediaFlags |= static_cast<uint32_t>(client->attributes().flags);
                } else if (stream >= AUDIO_STREAM_VOICE_CALL && stream < AUDIO_STREAM_CNT) {
                    nonMedia = true;
                }
            }
            handles.push_back(output->mIoHandle);
            bypass.push_back(media ? 0 : (nonMedia ? 1 : -1));
            trackFlags.push_back(mediaFlags);
        }
        pdx217UpdateDapActivity(handles.data(), bypass.data(), trackFlags.data(),
                handles.size(), source, destination);
        pdx217PublishDvsState();
    }
};

// Keep the forwarding client alive until the original manager is destroyed.
std::unique_ptr<Pdx217PolicyClient> gClient;
AudioPolicyInterface* gManager = nullptr;
} // namespace

extern "C" __attribute__((visibility("default")))
AudioPolicyInterface* createAudioPolicyManager(AudioPolicyClientInterface* clientInterface) {
    if (!clientInterface || gManager) return nullptr;
    auto proxy = std::make_unique<Pdx217PolicyClient>(clientInterface);
    Pdx217AudioPolicyManager* apm = nullptr;
    media::AudioPolicyConfig apmConfig;
    if (status_t status = proxy->getAudioPolicyConfig(&apmConfig); status == OK) {
        auto config = AudioPolicyConfig::loadFromApmAidlConfigWithFallback(apmConfig);
        apm = new Pdx217AudioPolicyManager(config,
                loadApmEngineLibraryAndCreateEngine(
                        config->getEngineLibraryNameSuffix(), apmConfig.engineConfig),
                proxy.get());
    } else {
        auto config = AudioPolicyConfig::loadFromApmXmlConfigWithFallback();
        apm = new Pdx217AudioPolicyManager(config,
                loadApmEngineLibraryAndCreateEngine(config->getEngineLibraryNameSuffix()),
                proxy.get());
    }
    proxy->setActivityPublisher([apm](int32_t source, int32_t destination) {
        apm->publishActivity(source, destination);
    });
    if (const status_t status = apm->initialize(); status != OK) {
        ALOGE("Default policy initialization failed: %d", status);
        proxy->setActivityPublisher({});
        delete apm;
        return nullptr;
    }
    apm->publishActivity();
    gClient = std::move(proxy);
    gManager = apm;
    ALOGI("Default YAAP policy manager with DAP move observer initialized");
    return apm;
}

extern "C" __attribute__((visibility("default")))
void destroyAudioPolicyManager(AudioPolicyInterface* manager) {
    if (manager == gManager) {
        gClient->setActivityPublisher({});
        delete manager;
        gManager = nullptr;
        gClient.reset();
    }
}
} // namespace android
