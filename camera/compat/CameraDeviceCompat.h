#pragma once

#include <android/hardware/camera/device/3.5/ICameraDevice.h>
#include <camera_metadata_hidden.h>
#include <system/camera_metadata.h>
#include <system/camera_vendor_tags.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace pdx217 {

namespace common = android::hardware::camera::common::V1_0;
namespace device = android::hardware::camera::device;

using android::sp;
using android::hardware::Return;
using android::hardware::hidl_handle;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using common::Status;
using device::V3_2::CameraMetadata;
using device::V3_5::ICameraDevice;

inline constexpr uint32_t kOpticalZoomTag = 0x8002ff00;
inline constexpr char kSection[] = "com.sonymobile.scaler";
inline constexpr char kTagName[] = "opticalZoomRatioRanges";
inline std::atomic<bool> gTagRegistered{false};

// Keep vendor tag operations private to the metadata shim.
inline const vendor_tag_ops_t kVendorOps = {
    [](const vendor_tag_ops_t*) -> int { return 1; },
    [](const vendor_tag_ops_t*, uint32_t* tags) {
        tags[0] = kOpticalZoomTag;
    },
    [](const vendor_tag_ops_t*, uint32_t tag) -> const char* {
        return tag == kOpticalZoomTag ? kSection : nullptr;
    },
    [](const vendor_tag_ops_t*, uint32_t tag) -> const char* {
        return tag == kOpticalZoomTag ? kTagName : nullptr;
    },
    [](const vendor_tag_ops_t*, uint32_t tag) -> int {
        return tag == kOpticalZoomTag ? TYPE_FLOAT : -1;
    },
    {}
};

inline hidl_vec<common::VendorTagSection> extendTags(
        const hidl_vec<common::VendorTagSection>& original) {
    for (const auto& section : original) {
        for (const auto& tag : section.tags) {
            if (tag.tagId == kOpticalZoomTag ||
                (section.sectionName == kSection && tag.tagName == kTagName)) {
                return original;
            }
        }
    }

    static const bool initialized =
        set_camera_metadata_vendor_ops(&kVendorOps) == 0;

    if (!initialized)
        return original;

    auto sections = original;

    for (auto& section : sections) {
        if (section.sectionName != kSection)
            continue;

        const size_t index = section.tags.size();
        section.tags.resize(index + 1);
        auto& tag = section.tags[index];

        tag.tagId = kOpticalZoomTag;
        tag.tagName = kTagName;
        tag.tagType = common::CameraMetadataType::FLOAT;

        gTagRegistered.store(true);
        ALOGI("Registered %s.%s", kSection, kTagName);
        return sections;
    }

    return original;
}

inline CameraMetadata extendMetadata(
        const std::string& id, const CameraMetadata& original) {

    if (!gTagRegistered.load() ||
        (id != "1" && id != "2" && id != "3" && id != "4") ||
        original.size() == 0) {
        return original;
    }

    using MetadataPtr = std::unique_ptr<
        camera_metadata_t, decltype(&free_camera_metadata)>;

    MetadataPtr src(
        allocate_copy_camera_metadata_checked(
            reinterpret_cast<const camera_metadata_t*>(original.data()),
            original.size()),
        free_camera_metadata);

    if (!src)
        return original;

    camera_metadata_ro_entry_t entry{};

    // Do not change lenses that have multiple optical focal lengths.
    if (find_camera_metadata_ro_entry(src.get(), 0x80040001, &entry) ||
        entry.type != TYPE_FLOAT || entry.count != 1) {
        return original;
    }

    if (!find_camera_metadata_ro_entry(src.get(), kOpticalZoomTag, &entry))
        return original;

    MetadataPtr dst(
        allocate_camera_metadata(
            get_camera_metadata_entry_count(src.get()) + 2,
            get_camera_metadata_data_count(src.get()) + 64),
        free_camera_metadata);

    if (!dst || append_camera_metadata(dst.get(), src.get()))
        return original;

    camera_metadata_ro_entry_t keys{};
    if (find_camera_metadata_ro_entry(
            dst.get(), ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,
            &keys) || keys.type != TYPE_INT32) {
        return original;
    }

    std::vector<int32_t> available(
        keys.data.i32, keys.data.i32 + keys.count);

    const int32_t key = static_cast<int32_t>(kOpticalZoomTag);

    if (std::find(available.begin(), available.end(), key) == available.end())
        available.push_back(key);

    const float range[] = {1.0f, 1.0f};

    if (update_camera_metadata_entry(
            dst.get(), keys.index, available.data(),
            available.size(), nullptr) ||
        add_camera_metadata_entry(dst.get(), kOpticalZoomTag, range, 2) ||
        sort_camera_metadata(dst.get())) {
        return original;
    }

    CameraMetadata result;
    result.resize(get_camera_metadata_compact_size(dst.get()));

    if (!copy_camera_metadata(result.data(), result.size(), dst.get()))
        return original;

    ALOGI("Camera %s: added fixed optical zoom range", id.c_str());
    return result;
}

class CameraDeviceCompat final : public ICameraDevice {
public:
    CameraDeviceCompat(const sp<ICameraDevice>& original, std::string id)
        : mOriginal(original), mId(std::move(id)) {}

    Return<void> getResourceCost(getResourceCost_cb cb) override {
        return mOriginal->getResourceCost(cb);
    }

    Return<void> getCameraCharacteristics(
            getCameraCharacteristics_cb cb) override {
        return mOriginal->getCameraCharacteristics(
            [&](Status status, const CameraMetadata& metadata) {
                cb(status, status == Status::OK
                    ? extendMetadata(mId, metadata) : metadata);
            });
    }

    Return<Status> setTorchMode(common::TorchMode mode) override {
        return mOriginal->setTorchMode(mode);
    }

    Return<void> open(
            const sp<device::V3_2::ICameraDeviceCallback>& callback,
            open_cb cb) override {
        return mOriginal->open(callback, cb);
    }

    Return<void> dumpState(const hidl_handle& fd) override {
        return mOriginal->dumpState(fd);
    }

    Return<void> getPhysicalCameraCharacteristics(
            const hidl_string& id,
            getPhysicalCameraCharacteristics_cb cb) override {
        return mOriginal->getPhysicalCameraCharacteristics(
            id, [&](Status status, const CameraMetadata& metadata) {
                cb(status, status == Status::OK
                    ? extendMetadata(id.c_str(), metadata) : metadata);
            });
    }

    Return<void> isStreamCombinationSupported(
            const device::V3_4::StreamConfiguration& streams,
            isStreamCombinationSupported_cb cb) override {
        return mOriginal->isStreamCombinationSupported(streams, cb);
    }

private:
    const sp<ICameraDevice> mOriginal;
    const std::string mId;
};

}
