// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <climits>
#include <cstddef>
#include <pthread.h>
#include <unistd.h>
#include <cstring>
#include <utility>
#include <media/audiohal/EffectHalInterface.h>

namespace android {

// Observe the existing DAP without changing its PCM or commands.
class Pdx217DapTrace final : public EffectHalInterface {
public:
    explicit Pdx217DapTrace(sp<EffectHalInterface> effect)
          : mEffect(std::move(effect)) {}

    status_t setInBuffer(const sp<EffectBufferHalInterface>& buffer) override {
        const auto ret = mEffect->setInBuffer(buffer);
        if (ret == OK) mIn = buffer;
        return ret;
    }

    status_t setOutBuffer(const sp<EffectBufferHalInterface>& buffer) override {
        const auto ret = mEffect->setOutBuffer(buffer);
        if (ret == OK) mOut = buffer;
        return ret;
    }

    status_t process() override {
        updatePlaybackBinding();
        const auto call = ++mCalls;
        constexpr size_t kSampleLimit = 512;
        const float* in = nullptr;
        float* out = nullptr;
        size_t total = 0;
        size_t count = 0;
        std::array<float, kSampleLimit> input;
        std::array<float, kSpectrumFrames * 2> spectrumInput;
        bool measureSpectrum = false;
        if (call % 64 == 1 && mFloatStereoWrite && mIn && mOut) {
            const auto* ib = mIn->audioBuffer();
            const auto* ob = mOut->audioBuffer();
            if (ib && ob && ib->f32 && ob->f32 && ib->frameCount == ob->frameCount
                    && ib->frameCount > 0 && ib->frameCount <= 32768
                    && ib->frameCount <= mIn->getSize() / (2 * sizeof(float))
                    && ob->frameCount <= mOut->getSize() / (2 * sizeof(float))) {
                total = ib->frameCount * 2;
                count = std::min(total, kSampleLimit);
                in = ib->f32;
                out = ob->f32;
                for (size_t i = 0; i < count; ++i) input[i] = in[i * total / count];
                if (mSampleRate.load() == 48000 && ib->frameCount >= kSpectrumFrames) {
                    std::copy_n(in, spectrumInput.size(), spectrumInput.begin());
                    measureSpectrum = true;
                }
            }
        }

        const auto ret = mEffect->process();
        if (ret == OK) {
            ++mSuccess;
        } else if (ret == -ENODATA) {
            ++mBypass;
        } else {
            ++mError;
        }

        if (ret == OK && measureSpectrum) {
            sampleSpectrum(spectrumInput.data(), out);
        }
        if (ret == OK && count != 0) {
            double inPower = 0, outPower = 0, deltaPower = 0;
            size_t changed = 0;
            bool finite = true;
            for (size_t i = 0; i < count; ++i) {
                const double x = input[i];
                const double y = out[i * total / count];
                if (!std::isfinite(x) || !std::isfinite(y)) {
                    finite = false;
                    break;
                }
                inPower += x * x;
                outPower += y * y;
                const double d = y - x;
                deltaPower += d * d;
                if (std::abs(d) > 1e-7) ++changed;
            }
            if (!finite) {
                ++mInvalid;
            } else if (inPower / count > 1e-10) {
                mInRms = static_cast<float>(std::sqrt(inPower / count));
                mOutRms = static_cast<float>(std::sqrt(outPower / count));
                mDeltaRms = static_cast<float>(std::sqrt(deltaPower / count));
                mLastCount = count;
                mLastChanged = changed;
                if (changed) ++mChangedBlocks;
                ++mMeasuredBlocks;
            }
        }
        return ret;
    }

    status_t processReverse() override { return mEffect->processReverse(); }

    status_t command(uint32_t cmdCode, uint32_t cmdSize, void* cmdData,
                     uint32_t* replySize, void* replyData) override {
        const auto ret = mEffect->command(cmdCode, cmdSize, cmdData, replySize, replyData);
        if (cmdCode == EFFECT_CMD_SET_PARAM) {
            ++mDapParamWrites;
            int32_t status = BAD_VALUE;
            if (ret == OK && replyData && replySize && *replySize >= sizeof(status)) {
                std::memcpy(&status, replyData, sizeof(status));
                if (status == OK) ++mDapParamSuccess;
            }
        }
        if (ret == OK && (cmdCode == EFFECT_CMD_INIT || cmdCode == EFFECT_CMD_SET_CONFIG ||
                          cmdCode == EFFECT_CMD_ENABLE) && replyData && replySize &&
                *replySize >= sizeof(int32_t)) {
            int32_t status;
            std::memcpy(&status, replyData, sizeof(status));
            if (status == OK) {
                // Revalidate once after reconfiguration, including a donor context reopen.
                mAttemptedIo.store(0);
                mBoundIo.store(0);
                mRouteStatus.store(NO_INIT);
            }
        }
        if (cmdCode == EFFECT_CMD_SET_CONFIG) {
            mFloatStereoWrite = false;
            mSampleRate.store(0);
            int32_t commandStatus = BAD_VALUE;
            if (ret == OK && cmdData && cmdSize == sizeof(effect_config_t)
                    && replySize && *replySize >= sizeof(commandStatus) && replyData) {
                std::memcpy(&commandStatus, replyData, sizeof(commandStatus));
                effect_config_t cfg{};
                std::memcpy(&cfg, cmdData, sizeof(cfg));
                if (commandStatus == OK) mSampleRate.store(cfg.inputCfg.samplingRate);
                mFloatStereoWrite = commandStatus == OK
                        && cfg.inputCfg.format == AUDIO_FORMAT_PCM_FLOAT
                        && cfg.outputCfg.format == AUDIO_FORMAT_PCM_FLOAT
                        && cfg.inputCfg.channels == AUDIO_CHANNEL_OUT_STEREO
                        && cfg.outputCfg.channels == AUDIO_CHANNEL_OUT_STEREO
                        && cfg.outputCfg.accessMode == EFFECT_BUFFER_ACCESS_WRITE;
            }
        }
        return ret;
    }

    status_t getDescriptor(effect_descriptor_t* descriptor) override {
        return mEffect->getDescriptor(descriptor);
    }

    status_t close() override { return mEffect->close(); }

    status_t dump(int fd) override {
        dprintf(fd, "    Pdx217DapIoBinding actualIo=%d boundIo=%d status=%d "
                    "attempts=%llu success=%llu paramWrites=%llu paramSuccess=%llu\n",
                mActualIo.load(), mBoundIo.load(), mRouteStatus.load(),
                static_cast<unsigned long long>(mRouteAttempts.load()),
                static_cast<unsigned long long>(mRouteSuccess.load()),
                static_cast<unsigned long long>(mDapParamWrites.load()),
                static_cast<unsigned long long>(mDapParamSuccess.load()));
        dprintf(fd, "    Pdx217DapTrace calls=%llu ok=%llu bypass=%llu error=%llu "
                     "floatStereoWrite=%d nonSilentBlocks=%llu changedBlocks=%llu "
                     "invalidBlocks=%llu lastSamples=%zu lastChanged=%zu "
                     "inRms=%.9g outRms=%.9g deltaRms=%.9g\n",
                static_cast<unsigned long long>(mCalls.load()),
                static_cast<unsigned long long>(mSuccess.load()),
                static_cast<unsigned long long>(mBypass.load()),
                static_cast<unsigned long long>(mError.load()),
                int(mFloatStereoWrite.load()),
                static_cast<unsigned long long>(mMeasuredBlocks.load()),
                static_cast<unsigned long long>(mChangedBlocks.load()),
                static_cast<unsigned long long>(mInvalid.load()),
                mLastCount.load(), mLastChanged.load(),
                double(mInRms.load()), double(mOutRms.load()), double(mDeltaRms.load()));
        if (mSpectrumBlocks.load() != 0) {
            dprintf(fd, "    Pdx217DapSpectrum blocks=%llu paramWrites=%llu "
                        "validMask=%#x gainDb[187,375,750,1500,3000,6000]=%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n",
                    static_cast<unsigned long long>(mSpectrumBlocks.load()),
                    static_cast<unsigned long long>(mSpectrumParamEpoch.load()),
                    unsigned(mSpectrumValid.load()),
                    double(mSpectrumGain[0].load()), double(mSpectrumGain[1].load()),
                    double(mSpectrumGain[2].load()), double(mSpectrumGain[3].load()),
                    double(mSpectrumGain[4].load()), double(mSpectrumGain[5].load()));
        }
        return mEffect->dump(fd);
    }

    status_t setDevices(const AudioDeviceTypeAddrVector& devices) override {
        return mEffect->setDevices(devices);
    }

private:
    static constexpr size_t kSpectrumFrames = 1024;
    static constexpr size_t kSpectrumBands = 6;
    // Bin-centered tones at 48 kHz keep the diagnostic cheap and deterministic.
    static double bandPower(const float* pcm, double coeff) {
        double p = 0;
        for (size_t ch = 0; ch < 2; ++ch) {
            double prev = 0, prev2 = 0;
            for (size_t i = 0; i < kSpectrumFrames; ++i) {
                const double sample = pcm[i * 2 + ch];
                if (!std::isfinite(sample)) return NAN;
                const double next = sample + coeff * prev - prev2;
                prev2 = prev;
                prev = next;
            }
            p += std::max(0.0, prev * prev + prev2 * prev2 - coeff * prev * prev2);
        }
        return p / (kSpectrumFrames * kSpectrumFrames);
    }

    void sampleSpectrum(const float* in, const float* out) {
        constexpr std::array<double, kSpectrumBands> coeffs = {
            1.9993976373924085, 1.9975909124103448, 1.9903694533443939,
            1.9615705608064609, 1.8477590650225735, 1.4142135623730951};
        unsigned valid = 0;
        for (size_t i = 0; i < coeffs.size(); ++i) {
            const double x = bandPower(in, coeffs[i]);
            const double y = bandPower(out, coeffs[i]);
            if (std::isfinite(x) && std::isfinite(y) && x > 1e-9) {
                mSpectrumGain[i].store(static_cast<float>(10.0 * std::log10(std::max(y, 1e-15) / x)));
                valid |= 1u << i;
            }
        }
        mSpectrumValid.store(valid);
        mSpectrumParamEpoch.store(mDapParamWrites.load());
        ++mSpectrumBlocks;
    }

    // AudioFlinger derives playback thread names from the actual I/O handle.
    static int32_t playbackIoFromName(const char* name) {
        constexpr char prefix[] = "AudioOut_";
        if (std::strncmp(name, prefix, sizeof(prefix) - 1) != 0) return 0;
        const char* cursor = name + sizeof(prefix) - 1;
        if (!*cursor) return 0;
        uint32_t value = 0;
        for (; *cursor; ++cursor) {
            const char ch = *cursor;
            uint32_t digit;
            if (ch >= '0' && ch <= '9') digit = ch - '0';
            else if (ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10;
            else return 0;
            if (value > (uint32_t(INT32_MAX) - digit) / 16u) return 0;
            value = value * 16u + digit;
        }
        return static_cast<int32_t>(value);
    }

    static int32_t currentPlaybackIo() {
        thread_local const int32_t io = [] {
            char name[16]{};
            if (pthread_getname_np(pthread_self(), name, sizeof(name)) != 0 ||
                    std::strlen(name) >= sizeof(name) - 1) return int32_t{0};
            return playbackIoFromName(name);
        }();
        return io;
    }

    void updatePlaybackBinding() {
        const int32_t io = currentPlaybackIo();
        mActualIo.store(io);
        if (io <= 0 || mAttemptedIo.load() == io) return;

        // The donor's vendor parameter changes the I/O handle and rebinds its pregain observer.
        // Send it once per new route or effect configuration, before processing the first block.
        mAttemptedIo.store(io);
        ++mRouteAttempts;
        struct IoParameter {
            int32_t status;
            uint32_t psize;
            uint32_t vsize;
            int32_t key;
            int32_t value;
        };
        static_assert(offsetof(IoParameter, key) == offsetof(effect_param_t, data));
        static_assert(sizeof(IoParameter) == sizeof(effect_param_t) + 2 * sizeof(int32_t));
        constexpr int32_t kDolbyIoHandle = 20;
        IoParameter param{0, sizeof(int32_t), sizeof(int32_t), kDolbyIoHandle, io};
        IoParameter reply{};
        uint32_t replySize = sizeof(int32_t);
        const status_t result = mEffect->command(EFFECT_CMD_SET_PARAM, sizeof(param),
                                                 &param, &replySize, &reply);
        const status_t status = result != OK ? result :
                (replySize < sizeof(reply.status) ? BAD_VALUE : reply.status);
        mRouteStatus.store(status);
        if (status == OK) {
            mBoundIo.store(io);
            ++mRouteSuccess;
        } else {
            mBoundIo.store(0);
        }
    }

    std::atomic<int32_t> mActualIo{0}, mAttemptedIo{0}, mBoundIo{0};
    std::atomic<status_t> mRouteStatus{NO_INIT};
    std::atomic<uint64_t> mRouteAttempts{0}, mRouteSuccess{0};
    std::atomic<uint64_t> mDapParamWrites{0}, mDapParamSuccess{0};

    const sp<EffectHalInterface> mEffect;
    sp<EffectBufferHalInterface> mIn, mOut;
    std::atomic<bool> mFloatStereoWrite{false};
    std::atomic<uint32_t> mSampleRate{0};
    std::array<std::atomic<float>, kSpectrumBands> mSpectrumGain{};
    std::atomic<unsigned> mSpectrumValid{0};
    std::atomic<uint64_t> mSpectrumBlocks{0}, mSpectrumParamEpoch{0};
    std::atomic<uint64_t> mCalls{0}, mSuccess{0}, mBypass{0}, mError{0};
    std::atomic<uint64_t> mMeasuredBlocks{0}, mChangedBlocks{0}, mInvalid{0};
    std::atomic<size_t> mLastCount{0}, mLastChanged{0};
    std::atomic<float> mInRms{0}, mOutRms{0}, mDeltaRms{0};
};

} // namespace android
