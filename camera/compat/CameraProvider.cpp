#define LOG_TAG "Pdx217CameraCompat"

#include <android/hardware/camera/provider/2.6/ICameraProvider.h>
#include <log/log.h>
#include "CameraDeviceCompat.h"
#include <dlfcn.h>
#include <sys/system_properties.h>
#include <string>

using android::sp;
using android::status_t;
using android::hardware::Return;
using android::hardware::hidl_bitfield;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;

namespace provider = android::hardware::camera::provider;
namespace common = android::hardware::camera::common::V1_0;

using provider::V2_6::ICameraProvider;
using provider::V2_6::CameraIdAndStreamCombination;
using provider::V2_4::ICameraProviderCallback;
using provider::V2_5::DeviceState;
using common::Status;
using common::VendorTagSection;

namespace {

class CameraProviderCompat final : public ICameraProvider {
public:
    explicit CameraProviderCompat(const sp<ICameraProvider>& original)
        : mOriginal(original) {}

    Return<Status> setCallback(
            const sp<ICameraProviderCallback>& callback) override {
        return mOriginal->setCallback(callback);
    }

    Return<void> getVendorTags(getVendorTags_cb callback) override {
        return mOriginal->getVendorTags(
            [&](Status status, const hidl_vec<VendorTagSection>& sections) {
                if (status == Status::OK) {
                    for (const auto& section : sections) {
                        std::string name = section.sectionName.c_str();

                        if (name.find("com.sonymobile.") != 0)
                            continue;

                        for (const auto& tag : section.tags) {
                            ALOGI("VendorTag %s.%s id=0x%08x type=%d",
                                  section.sectionName.c_str(),
                                  tag.tagName.c_str(),
                                  tag.tagId,
                                  static_cast<int>(tag.tagType));
                        }
                    }
                }

                callback(status, status == Status::OK
                ? pdx217::extendTags(sections) : sections);
            });
    }

    Return<void> getCameraIdList(getCameraIdList_cb callback) override {
        return mOriginal->getCameraIdList(callback);
    }

    Return<void> isSetTorchModeSupported(
            isSetTorchModeSupported_cb callback) override {
        return mOriginal->isSetTorchModeSupported(callback);
    }

    Return<void> getCameraDeviceInterface_V1_x(
            const hidl_string& name,
            getCameraDeviceInterface_V1_x_cb callback) override {
        return mOriginal->getCameraDeviceInterface_V1_x(name, callback);
    }

    Return<void> getCameraDeviceInterface_V3_x(
            const hidl_string& name,
            getCameraDeviceInterface_V3_x_cb callback) override {
        ALOGI("Camera device requested: %s", name.c_str());
        return mOriginal->getCameraDeviceInterface_V3_x(
    name, [&](Status status,
        const sp<android::hardware::camera::device::V3_2::ICameraDevice>& dev) {
        if (status == Status::OK && dev != nullptr) {
            auto cast = pdx217::ICameraDevice::castFrom(dev);
            if (cast.isOk()) {
                sp<pdx217::ICameraDevice> original = cast;
                if (original != nullptr) {
                    std::string id = name.c_str();
                    id = id.substr(id.find_last_of('/') + 1);
                    auto wrapped =
                        sp<pdx217::CameraDeviceCompat>::make(original, id);
                    callback(status, wrapped);
                    return;
                }
            }
        }
        callback(status, dev);
    });
    }

    Return<void> notifyDeviceStateChange(
            hidl_bitfield<DeviceState> state) override {
        return mOriginal->notifyDeviceStateChange(state);
    }

    Return<void> getConcurrentStreamingCameraIds(
            getConcurrentStreamingCameraIds_cb callback) override {
        return mOriginal->getConcurrentStreamingCameraIds(callback);
    }

    Return<void> isConcurrentStreamCombinationSupported(
            const hidl_vec<CameraIdAndStreamCombination>& configs,
            isConcurrentStreamCombinationSupported_cb callback) override {
        return mOriginal->isConcurrentStreamCombinationSupported(
                configs, callback);
    }

private:
    const sp<ICameraProvider> mOriginal;
};

sp<ICameraProvider> gCompatProvider;


}

extern "C" __attribute__((visibility("default")))
status_t pdx217_register_provider(
        ICameraProvider* self,
        const std::string& name) {
    ALOGI("Provider registration: %s", name.c_str());

    if (name != "internal/0")
        return self->registerAsService(name);

    sp<ICameraProvider> backend(self);
    auto wrapper = sp<CameraProviderCompat>::make(backend);

    // Load the experimental frontend only when explicitly enabled.
    char aidlMode[PROP_VALUE_MAX] = {};
    __system_property_get("persist.vendor.camera.pdx217.aidl", aidlMode);
    if (std::string(aidlMode) == "1") {
        void* library = dlopen("libpdx217_camera_aidl_bridge.so", RTLD_NOW | RTLD_LOCAL);
        if (library) {
            using Register = bool (*)(ICameraProvider*, const char*);
            auto reg = reinterpret_cast<Register>(
                    dlsym(library, "pdx217_register_aidl_provider"));
            if (reg && reg(wrapper.get(), name.c_str())) {
                gCompatProvider = wrapper;
                return 0;
            }
            // Keep the library mapped because its Binder pool may already be running.
        } else {
            ALOGE("Cannot load AIDL bridge: %s", dlerror());
        }
        ALOGE("AIDL registration failed; retaining HIDL provider");
    }

    status_t result = wrapper->registerAsService(name);

    if (result == 0) {
        gCompatProvider = wrapper;
        ALOGI("PDX217 camera provider compatibility layer registered");
    } else {
        ALOGE("Compatibility provider registration failed: %d", result);
    }

    return result;
}
