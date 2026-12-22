// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "Pdx217ViiiEffectWorker"
#include <aidl/android/hardware/audio/effect/BnFactory.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android-base/logging.h>
#include <dlfcn.h>
#include <array>
#include <cstdio>
#include <mutex>
#include <vector>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <cstdint>

namespace {
using namespace aidl::android::hardware::audio::effect;
using aidl::android::media::audio::common::AudioUuid;
using Create = binder_exception_t (*)(const AudioUuid*, std::shared_ptr<IEffect>*);
using Destroy = binder_exception_t (*)(const std::shared_ptr<IEffect>&);
using Query = binder_exception_t (*)(const AudioUuid*, Descriptor*);

const std::pair<const char*, const char*> kEffects[] = {
    {"libswdapaidl.so", "9d4921da-8225-4f29-aefa-39537a04bcaa"},
    {"libdlbvolaidl.so", "40f66c8b-5aa5-4345-8919-53ec431aaa98"},
    {"libdlbvolaidl.so", "21d14087-558a-4f21-94a9-5002dce64bce"},
    {"libdlbvolaidl.so", "6aff229c-30c6-4cc8-9957-dbfe5c1bd7f6"},
    {"libdlbvolaidl.so", "1f0091e3-6ad8-40fe-9b09-5948f9a26e7e"},
    {"libswgamedapaidl.so", "3783c334-d3a0-4d13-874f-0032e5fb80e2"},


};

AudioUuid uuidFor(const char* s) {
    unsigned lo, mid, hi, clk, n[6];
    CHECK_EQ(std::sscanf(s, "%8x-%4x-%4x-%4x-%2x%2x%2x%2x%2x%2x",
                         &lo,&mid,&hi,&clk,&n[0],&n[1],&n[2],&n[3],&n[4],&n[5]), 10);
    AudioUuid u{};
    u.timeLow = static_cast<int32_t>(lo);
    u.timeMid = static_cast<int32_t>(mid);
    u.timeHiAndVersion = static_cast<int32_t>(hi);
    u.clockSeq = static_cast<int32_t>(clk);
    using Node = decltype(u.node)::value_type;
    u.node = {static_cast<Node>(n[0]),static_cast<Node>(n[1]),
              static_cast<Node>(n[2]),static_cast<Node>(n[3]),
              static_cast<Node>(n[4]),static_cast<Node>(n[5])};
    return u;
}
ndk::ScopedAStatus status(binder_exception_t code) {
    return code == EX_NONE ? ndk::ScopedAStatus::ok() : ndk::ScopedAStatus::fromExceptionCode(code);
}
struct Plugin {
    AudioUuid uuid;
    void* library = nullptr;
    Create create = nullptr;
    Destroy destroy = nullptr;
    Query query = nullptr;
    Descriptor descriptor;
};

class Worker final : public BnFactory {
public:
    Worker() {
        for (const auto& [file, id] : kEffects) {
            const std::string path = std::string("/vendor/lib64/pdx217-viii-audio/") + file;
            Plugin p;
            p.uuid = uuidFor(id);
            p.library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!p.library) {
                LOG(ERROR) << path << ": " << dlerror();
                continue;
            }
            p.create = reinterpret_cast<Create>(dlsym(p.library, "createEffect"));
            p.destroy = reinterpret_cast<Destroy>(dlsym(p.library, "destroyEffect"));
            p.query = reinterpret_cast<Query>(dlsym(p.library, "queryEffect"));
            if (!p.create || !p.destroy || !p.query ||
                p.query(&p.uuid, &p.descriptor) != EX_NONE || p.descriptor.common.id.uuid != p.uuid) {
                LOG(ERROR) << "Failed descriptor validation: " << path;
                // Avoid unloading code with static objects used by other donor effects.
                continue;
            }
            // DVL only reports stream gain; its native process routine does not write PCM.
            if (std::string(file) == "libdlbvolaidl.so") {
                const auto& flags = p.descriptor.common.flags;
                if (!flags.bypass || flags.type != Flags::Type::INSERT ||
                    flags.hwAcceleratorMode != Flags::HardwareAccelerator::NONE ||
                    (flags.volume != Flags::Volume::MONITOR &&
                     flags.volume != Flags::Volume::IND)) {
                    LOG(ERROR) << "DVL rejected: " << id
                               << " unsafe flags " << flags.toString();
                    continue;
                }
                LOG(INFO) << "DVL registered: " << id << " flags " << flags.toString();
            }
            LOG(INFO) << "Loaded " << p.descriptor.common.name;
            mPlugins.emplace_back(std::move(p));
        }
    }
    ndk::ScopedAStatus queryEffects(const std::optional<AudioUuid>& type,
                                  const std::optional<AudioUuid>& impl,
                                  const std::optional<AudioUuid>& proxy,
                                  std::vector<Descriptor>* out) override {
        if(!out) return status(EX_ILLEGAL_ARGUMENT);
        out->clear();
        for (const auto& p : mPlugins) {
            const auto& id = p.descriptor.common.id;
            if ((!type || *type == id.type) && (!impl || *impl == id.uuid) &&
                (!proxy || id.proxy == proxy)) out->push_back(p.descriptor);
        }
        return status(EX_NONE);
    }
    ndk::ScopedAStatus queryProcessing(const std::optional<Processing::Type>&,
                                      std::vector<Processing>* out) override {
        if (!out) return status(EX_ILLEGAL_ARGUMENT);
        out->clear();
        return status(EX_NONE);
    }
    ndk::ScopedAStatus createEffect(const AudioUuid& uuid, std::shared_ptr<IEffect>* out) override {
        if (!out) return status(EX_ILLEGAL_ARGUMENT);
        std::lock_guard lock(mMutex);
        for (auto it = mEffects.begin(); it != mEffects.end();) {
            if (it->second.first.expired()) it = mEffects.erase(it); else ++it;
        }
        for (size_t i = 0; i < mPlugins.size(); ++i) {
            auto& p = mPlugins[i];
            if (p.uuid != uuid) continue;
            auto ret = p.create(&uuid, out);
            if (ret != EX_NONE) return status(ret);
            if (!*out) return status(EX_NULL_POINTER);
            mEffects[(*out)->asBinder().get()] = {std::weak_ptr<IEffect>(*out), i};
            return status(EX_NONE);
        }
        return status(EX_ILLEGAL_ARGUMENT);
    }
    ndk::ScopedAStatus destroyEffect(const std::shared_ptr<IEffect>& effect) override {
        if (!effect) return status(EX_ILLEGAL_ARGUMENT);
        std::lock_guard lock(mMutex);
        const auto it = mEffects.find(effect->asBinder().get());
        if (it == mEffects.end()) return status(EX_ILLEGAL_ARGUMENT);
        auto ret = mPlugins.at(it->second.second).destroy(effect);
        if (ret == EX_NONE) mEffects.erase(it);
        return status(ret);
    }
private:
    std::vector<Plugin> mPlugins;
    std::mutex mMutex;
    std::map<AIBinder*, std::pair<std::weak_ptr<IEffect>, size_t>> mEffects;
};
} // namespace

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    auto factory = ndk::SharedRefBase::make<Worker>();
    const auto serviceName = std::string(IFactory::descriptor) + "/pdx217_viii";
    const auto res = AServiceManager_addService(factory->asBinder().get(), serviceName.c_str());
    if (res != STATUS_OK) return 1;
    ABinderProcess_joinThreadPool();
    return 1;
}
