// SPDX-License-Identifier: Apache-2.0
#include <aidl/vendor/pdx217/stamina/BnInputBoost.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/binder_ibinder.h>
#include <dlfcn.h>
#include <log/log.h>
#include <mutex>
#include <memory>
#include <string>

using aidl::vendor::pdx217::stamina::BnInputBoost;

class InputBoost final : public BnInputBoost {
    using Acquire = int (*)(int, int, int*, int);
    using Release = int (*)(int);
    struct Client {
        InputBoost* owner;
    };

    std::mutex mutex_;
    void* library_ = nullptr;
    Acquire acquire_ = nullptr;
    Release release_ = nullptr;
    int handle_ = -1;
    ndk::SpAIBinder client_;
    Client* cookie_ = nullptr;
    AIBinder_DeathRecipient* death_ = nullptr;

    bool connect() {
        if (acquire_ && release_) return true;
        library_ = dlopen("libqti-perfd-client.so", RTLD_NOW | RTLD_LOCAL);
        if (!library_) {
            ALOGE("Pdx217InputBoost: dlopen failed: %s", dlerror());
            return false;
        }
        acquire_ = reinterpret_cast<Acquire>(dlsym(library_, "perf_lock_acq"));
        release_ = reinterpret_cast<Release>(dlsym(library_, "perf_lock_rel"));
        if (acquire_ && release_) return true;
        dlclose(library_);
        library_ = nullptr;
        acquire_ = nullptr;
        release_ = nullptr;
        return false;
    }

    int releaseLocked() {
        if (handle_ <= 0) return 0;
        int result = release_(handle_);
        ALOGI("Pdx217InputBoost: release handle=%d result=%d", handle_, result);
        if (result >= 0) handle_ = -1;
        return result;
    }

    static void died(void* data) {
        auto* cookie = static_cast<Client*>(data);
        auto* self = cookie->owner;
        std::lock_guard lock(self->mutex_);
        if (self->cookie_ != cookie) return;
        self->releaseLocked();
        self->cookie_ = nullptr;
        self->client_ = {};
    }

    static void unlinked(void* data) {
        delete static_cast<Client*>(data);
    }

    void detachLocked() {
        auto* cookie = cookie_;
        cookie_ = nullptr;
        if (cookie && client_.get()) {
            AIBinder_unlinkToDeath(client_.get(), death_, cookie);
        }
        client_ = {};
    }

public:
    InputBoost() : death_(AIBinder_DeathRecipient_new(died)) {
        AIBinder_DeathRecipient_setOnUnlinked(death_, unlinked);
    }

    ndk::ScopedAStatus setInputBoostDisabled(bool disabled,
            const ndk::SpAIBinder& client, int32_t* result) override {
        std::lock_guard lock(mutex_);
        *result = -1;
        if (!client.get() || !AIBinder_isRemote(client.get()) || !connect()) {
            return ndk::ScopedAStatus::ok();
        }
        if (client_.get() && client_.get() != client.get()) {
            return ndk::ScopedAStatus::ok();
        }
        if (!disabled) {
            *result = releaseLocked();
            if (*result >= 0) detachLocked();
            return ndk::ScopedAStatus::ok();
        }
        if (handle_ > 0 && client_.get()) {
            *result = handle_;
            return ndk::ScopedAStatus::ok();
        }
        // Clean up a lock left by a failed release after client death.
        if (handle_ > 0 && releaseLocked() < 0) return ndk::ScopedAStatus::ok();
        auto* cookie = new Client{this};
        if (AIBinder_linkToDeath(client.get(), death_, cookie) != STATUS_OK) {
            // NDK invokes onUnlinked even on a failed link.
            return ndk::ScopedAStatus::ok();
        }
        client_ = client;
        cookie_ = cookie;
        // Stock PRO-I TouchBoostFeature requests this reset with duration zero.
        int resources[] = {0x42c08000, 0};
        int resultHandle = acquire_(0, 0, resources, 2);
        ALOGI("Pdx217InputBoost: acquire handle=%d", resultHandle);
        if (resultHandle > 0) {
            handle_ = resultHandle;
            *result = handle_;
        } else {
            detachLocked();
        }
        return ndk::ScopedAStatus::ok();
    }
};

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    auto service = ndk::SharedRefBase::make<InputBoost>();
    const std::string name = std::string(InputBoost::descriptor) + "/default";
    if (AServiceManager_addService(service->asBinder().get(), name.c_str()) != STATUS_OK) {
        ALOGE("Pdx217InputBoost: registration failed");
        return 1;
    }
    ABinderProcess_startThreadPool();
    ABinderProcess_joinThreadPool();
    return 1;
}
