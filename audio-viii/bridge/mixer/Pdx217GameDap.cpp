// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217GameDap"
#include "Pdx217GameDap.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <media/audiohal/EffectBufferHalInterface.h>
#include <media/audiohal/EffectHalInterface.h>
#include <media/audiohal/EffectsFactoryHalInterface.h>
#include <utils/Log.h>

namespace android {
namespace {
constexpr audio_channel_mask_t kGameMask = static_cast<audio_channel_mask_t>(0xc003f);
constexpr effect_uuid_t kGameDap = {
    0x3783c334, 0xd3a0, 0x4d13, 0x874f, {0x00, 0x32, 0xe5, 0xfb, 0x80, 0xe2}
};

class GameDapBufferProvider final : public CopyBufferProvider {
public:
    GameDapBufferProvider(audio_channel_mask_t input, audio_channel_mask_t output,
            uint32_t rate, int32_t session, size_t frames)
          : CopyBufferProvider(sizeof(float) * 8, sizeof(float) * 2, frames),
            mFallback(input, output, AUDIO_FORMAT_PCM_FLOAT, 0),
            mFrames(frames) {
        if (!mFallback.isValid()) return;
        mFactory = EffectsFactoryHalInterface::create();
        effect_descriptor_t descriptor{};
        if (!mFactory || mFactory->getDescriptor(&kGameDap, &descriptor) != OK ||
                (descriptor.flags & EFFECT_FLAG_HW_ACC_MASK) != 0 ||
                (descriptor.flags & EFFECT_FLAG_OFFLOAD_MASK) != 0 ||
                (descriptor.flags & EFFECT_FLAG_NO_PROCESS_MASK) == EFFECT_FLAG_NO_PROCESS) {
            return;
        }
        if (mFactory->createEffect(&kGameDap, session, -2, AUDIO_PORT_HANDLE_NONE, &mEffect)
                != OK || !mEffect) return;
        if (!command(EFFECT_CMD_INIT, 0, nullptr)) return;

        effect_config_t config{};
        config.inputCfg.channels = input;
        config.outputCfg.channels = output;
        config.inputCfg.format = config.outputCfg.format = AUDIO_FORMAT_PCM_FLOAT;
        config.inputCfg.samplingRate = config.outputCfg.samplingRate = rate;
        config.inputCfg.accessMode = EFFECT_BUFFER_ACCESS_READ;
        config.outputCfg.accessMode = EFFECT_BUFFER_ACCESS_WRITE;
        config.inputCfg.mask = config.outputCfg.mask = EFFECT_CONFIG_SMP_RATE |
                EFFECT_CONFIG_CHANNELS | EFFECT_CONFIG_FORMAT | EFFECT_CONFIG_ACC_MODE;
        config.inputCfg.buffer.frameCount = config.outputCfg.buffer.frameCount = frames;
        if (mFactory->mirrorBuffer(nullptr, frames * mInputFrameSize, &mIn) != OK ||
                mFactory->mirrorBuffer(nullptr, frames * mOutputFrameSize, &mOut) != OK) return;
        if (mEffect->setInBuffer(mIn) != OK || mEffect->setOutBuffer(mOut) != OK) return;
        if (!command(EFFECT_CMD_SET_CONFIG, sizeof(config), &config) ||
                !command(EFFECT_CMD_ENABLE, 0, nullptr)) return;

        mReady = true;
        ALOGI("GameDAP initialized session=%d input=%#x output=%#x frames=%zu",
                session, static_cast<unsigned>(input), static_cast<unsigned>(output), frames);
    }

    ~GameDapBufferProvider() override {
        if (mEffect) mEffect->close();
    }

    bool isValid() const { return mReady; }

    void copyFrames(void* dst, const void* src, size_t frames) override {
        if (mReady && frames != 0 && frames <= mFrames) {
            // Detect incomplete donor output instead of playing uninitialized samples.
            auto* out = static_cast<float*>(dst);
            std::fill_n(out, frames * 2, std::numeric_limits<float>::quiet_NaN());
            mIn->setExternalData(const_cast<void*>(src));
            mIn->setFrameCount(frames);
            mIn->update(frames * mInputFrameSize);
            mOut->setExternalData(dst);
            mOut->setFrameCount(frames);
            mOut->update(frames * mOutputFrameSize);
            if (mEffect->process() == OK) {
                mOut->commit(frames * mOutputFrameSize);
                if (std::all_of(out, out + frames * 2,
                                [](float v) { return std::isfinite(v); })) {
                    if (!mLoggedOutput && std::any_of(out, out + frames * 2,
                                [](float v) { return std::abs(v) > 1e-7f; })) {
                        ALOGI("GameDAP produced non-silent stereo PCM frames=%zu", frames);
                        mLoggedOutput = true;
                    }
                    return;
                }
            }
            // Retain the normal AOSP downmix for the remaining lifetime of this track.
            mReady = false;
            ALOGW("GameDAP failed; retaining the standard channel mixer");
        }
        mFallback.copyFrames(dst, src, frames);
    }

private:
    bool command(uint32_t code, uint32_t size, void* data) {
        int32_t result = INVALID_OPERATION;
        uint32_t reply = sizeof(result);
        const auto status = mEffect->command(code, size, data, &reply, &result);
        if (status == OK && reply == sizeof(result) && result == OK) return true;
        ALOGW("GameDAP command %u failed status=%d result=%d", code, status, result);
        return false;
    }

    ChannelMixBufferProvider mFallback;
    const size_t mFrames;
    sp<EffectsFactoryHalInterface> mFactory;
    sp<EffectHalInterface> mEffect;
    sp<EffectBufferHalInterface> mIn;
    sp<EffectBufferHalInterface> mOut;
    bool mReady = false;
    bool mLoggedOutput = false;
};
}

std::unique_ptr<PassthruBufferProvider> createPdx217GameDap(
        audio_channel_mask_t input, audio_channel_mask_t output,
        uint32_t rate, int32_t session, size_t frames) {
    if (input != kGameMask || output != AUDIO_CHANNEL_OUT_STEREO ||
            rate != 48000 || frames == 0) return nullptr;
    auto provider = std::make_unique<GameDapBufferProvider>(input, output, rate, session, frames);
    if (!provider->isValid()) {
        ALOGW("GameDAP unavailable; using the existing YAAP downmixer");
        return nullptr;
    }
    return provider;
}
}
