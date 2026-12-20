#pragma once

#include <system/camera_metadata.h>
#include <system/camera_vendor_tags.h>
#include <camera_metadata_hidden.h>
#include <log/log.h>
#include <cstring>
#include <algorithm>
#include <memory>
#include <vector>

namespace pdx217::hlg {
constexpr uint32_t kCinemaProfile = 0x80010013;
constexpr uint32_t kUsecase = 0x8001001b;
constexpr uint32_t kVagueControl = 0x80010011;
constexpr uint32_t kSonyFocalLength = 0x80040000;
constexpr uint8_t kCinemaHlg = 9;
constexpr uint8_t kCinemaUsecase = 2;

struct CompatVendorTag {
    uint32_t id;
    const char* section;
    const char* name;
    int type;
};
inline constexpr CompatVendorTag kCompatVendorTags[] = {
    {kCinemaProfile, "com.sonymobile.control", "cinemaProfile", TYPE_BYTE},
    {kUsecase, "com.sonymobile.control", "usecase", TYPE_BYTE},
    {kVagueControl, "com.sonymobile.control", "vagueControlMode", TYPE_BYTE},
    {kSonyFocalLength, "com.sonymobile.lens", "focalLength", TYPE_FLOAT},
    {0x80000001, "com.sonymobile.statistics", "objectSelectTriggerArea", TYPE_INT32},
    {0x80000004, "com.sonymobile.statistics", "faceSmileScoresMode", TYPE_BYTE},
    {0x80000005, "com.sonymobile.statistics", "sceneDetectMode", TYPE_BYTE},
    {0x80000006, "com.sonymobile.statistics", "conditionDetectMode", TYPE_BYTE},
    {0x8001000b, "com.sonymobile.control", "distortionCorrectionMode", TYPE_BYTE},
    {0x8001000c, "com.sonymobile.control", "fusionMode", TYPE_BYTE},
    {0x80040001, "com.sonymobile.lens", "availableFocalLengths", TYPE_FLOAT},
    {0x80070000, "com.sonymobile.logicalMultiCamera", "mode", TYPE_BYTE},
    {0x80070002, "com.sonymobile.logicalMultiCamera", "availableModes", TYPE_BYTE},
    {0x80070004, "com.sonymobile.logicalMultiCamera", "availableBokehFocalLengths", TYPE_FLOAT},
    {0x80010026, "com.sonymobile.control", "availableDistortionCorrectionModes", TYPE_BYTE},
    {0x8002ff00, "com.sonymobile.scaler", "opticalZoomRatioRanges", TYPE_FLOAT},
    {0x8007ff00, "com.sonymobile.logicalMultiCamera", "availableBokehZoomRatioRanges", TYPE_FLOAT},
    {0x80070001, "com.sonymobile.logicalMultiCamera", "bokehStrength", TYPE_FLOAT},
};
inline const CompatVendorTag* compatVendorTag(uint32_t id) {
    for (const auto& t : kCompatVendorTags)
        if (t.id == id) return &t;
    return nullptr;
}
inline const vendor_tag_ops_t kVendorOps = {
    [](const vendor_tag_ops_t*) -> int { return sizeof(kCompatVendorTags)/sizeof(kCompatVendorTags[0]); },
    [](const vendor_tag_ops_t*, uint32_t* tags) {
        for (const auto& t : kCompatVendorTags) *tags++ = t.id;
    },
    [](const vendor_tag_ops_t*, uint32_t id) -> const char* {
        const auto* t = compatVendorTag(id); return t ? t->section : nullptr;
    },
    [](const vendor_tag_ops_t*, uint32_t id) -> const char* {
        const auto* t = compatVendorTag(id); return t ? t->name : nullptr;
    },
    [](const vendor_tag_ops_t*, uint32_t id) -> int {
        const auto* t = compatVendorTag(id); return t ? t->type : -1;
    },
    {}
};

using Metadata = std::unique_ptr<camera_metadata_t, decltype(&free_camera_metadata)>;

inline Metadata readMetadata(const void* data, size_t bytes) {
    if (!data || !bytes || bytes > 16 * 1024 * 1024)
        return Metadata(nullptr, free_camera_metadata);
    return Metadata(allocate_copy_camera_metadata_checked(
            static_cast<const camera_metadata_t*>(data), bytes), free_camera_metadata);
}

inline bool put(camera_metadata_t* data, uint32_t tag, uint8_t type,
                const void* value, size_t count) {
    camera_metadata_entry_t entry{};
    if (find_camera_metadata_entry(data, tag, &entry) == 0) {
        if (entry.type != type) return false;
        return update_camera_metadata_entry(data, entry.index, value, count, nullptr) == 0;
    }
    return add_camera_metadata_entry(data, tag, value, count) == 0;
}

inline bool ensureVendorOps() {
    // The tag table belongs to the hidden static metadata copy, not the Sony HAL.
    static const bool ready = set_camera_metadata_vendor_ops(&kVendorOps) == 0;
    return ready;
}

template<class Bytes>
bool translate(Bytes& bytes, bool session) {
    if (!ensureVendorOps()) return false;
    auto original = readMetadata(bytes.data(), bytes.size());
    if (bytes.size() && !original) return false;
    const size_t entries = original ? get_camera_metadata_entry_count(original.get()) : 0;
    const size_t data = original ? get_camera_metadata_data_count(original.get()) : 0;
    Metadata out(allocate_camera_metadata(entries + 4, data + 64), free_camera_metadata);
    if (!out || (original && append_camera_metadata(out.get(), original.get()) != 0))
        return false;
    const int32_t fps[] = {30, 30};
    if (!put(out.get(), kUsecase, TYPE_BYTE, &kCinemaUsecase, 1) ||
        !put(out.get(), ANDROID_CONTROL_AE_TARGET_FPS_RANGE, TYPE_INT32, fps, 2))
        return false;
    if (!session && !put(out.get(), kCinemaProfile, TYPE_BYTE, &kCinemaHlg, 1))
        return false;
    if (sort_camera_metadata(out.get()) != 0) return false;
    const size_t size = get_camera_metadata_size(out.get());
    bytes.resize(size);
    memcpy(bytes.data(), out.get(), size);
    return true;
}
// Check the backend's own vendor capabilities before exposing experimental HLG.
template<class Bytes>
bool hasNativeHlg(const Bytes& bytes) {
    auto metadata=readMetadata(bytes.data(),bytes.size());
    if (!metadata) return false;
    camera_metadata_entry_t profiles{},usecases{};
    if (find_camera_metadata_entry(metadata.get(),0x8001002e,&profiles) ||
        profiles.type!=TYPE_BYTE || !profiles.count ||
        find_camera_metadata_entry(metadata.get(),0x80010032,&usecases) ||
        usecases.type!=TYPE_BYTE || !usecases.count) return false;
    return std::find(profiles.data.u8,profiles.data.u8+profiles.count,kCinemaHlg)
                !=profiles.data.u8+profiles.count &&
           std::find(usecases.data.u8,usecases.data.u8+usecases.count,kCinemaUsecase)
                !=usecases.data.u8+usecases.count;
}
// This opt-in capability is not a claim of all mandatory Camera2 combinations.
template<class Bytes>
bool advertiseForTest(Bytes& bytes) {
    auto original=readMetadata(bytes.data(),bytes.size());
    if (!original) return false;
    camera_metadata_entry_t caps{},keys{},configs{},durations{},stalls{};
    if (find_camera_metadata_entry(original.get(),ANDROID_REQUEST_AVAILABLE_CAPABILITIES,&caps) ||
        caps.type!=TYPE_BYTE || !caps.count ||
        find_camera_metadata_entry(original.get(),ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,&keys) ||
        keys.type!=TYPE_INT32 || !keys.count ||
        find_camera_metadata_entry(original.get(),ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,&configs) ||
        configs.type!=TYPE_INT32 || !configs.count || configs.count%4 ||
        find_camera_metadata_entry(original.get(),ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,&durations) ||
        durations.type!=TYPE_INT64 || !durations.count || durations.count%4 ||
        find_camera_metadata_entry(original.get(),ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,&stalls) ||
        stalls.type!=TYPE_INT64 || !stalls.count || stalls.count%4) return false;
    const uint8_t tenBit=ANDROID_REQUEST_AVAILABLE_CAPABILITIES_DYNAMIC_RANGE_TEN_BIT;
    std::vector<uint8_t> capabilities(caps.data.u8,caps.data.u8+caps.count);
    if (std::find(capabilities.begin(),capabilities.end(),tenBit)!=capabilities.end())
        return true; // Do not overwrite a real existing capability.
    capabilities.push_back(tenBit);
    std::vector<int32_t> characteristicKeys(keys.data.i32,keys.data.i32+keys.count);
    for (int32_t key:{int32_t(ANDROID_REQUEST_AVAILABLE_DYNAMIC_RANGE_PROFILES_MAP),
                     int32_t(ANDROID_REQUEST_RECOMMENDED_TEN_BIT_DYNAMIC_RANGE_PROFILE)}) {
        if (std::find(characteristicKeys.begin(),characteristicKeys.end(),key)==
                characteristicKeys.end()) characteristicKeys.push_back(key);
    }
    std::vector<int32_t> sizes(configs.data.i32,configs.data.i32+configs.count);
    std::vector<int64_t> minimum(durations.data.i64,durations.data.i64+durations.count);
    std::vector<int64_t> stall(stalls.data.i64,stalls.data.i64+stalls.count);
    // Add only sizes already observed with native HLG output.
    const int32_t verified[][2]={{1920,1080},{2520,1080},{3840,2160},{3840,1644}};
    for (const auto& dim:verified) {
        bool havePrivate=false,haveP010=false;
        for (size_t i=0;i+3<sizes.size();i+=4) {
            if (sizes[i+1]!=dim[0] || sizes[i+2]!=dim[1] || sizes[i+3]!=0) continue;
            havePrivate|=sizes[i]==0x22;
            haveP010|=sizes[i]==0x36;
        }
        if (!havePrivate || haveP010) continue;
        sizes.insert(sizes.end(),{0x36,dim[0],dim[1],0});
        minimum.insert(minimum.end(),{0x36,dim[0],dim[1],33333334});
        stall.insert(stall.end(),{0x36,dim[0],dim[1],0});
    }
    const int64_t profiles[]={2,2,0}; // HLG10 with HLG10 only; no mixed SDR claims.
    const int64_t recommended=2;
    const size_t extra=capabilities.size()+4*characteristicKeys.size()+
            4*sizes.size()+8*(minimum.size()+stall.size())+256;
    Metadata out(allocate_camera_metadata(get_camera_metadata_entry_count(original.get())+8,
            get_camera_metadata_data_count(original.get())+extra),free_camera_metadata);
    if (!out || append_camera_metadata(out.get(),original.get()) ||
        !put(out.get(),ANDROID_REQUEST_AVAILABLE_CAPABILITIES,TYPE_BYTE,
             capabilities.data(),capabilities.size()) ||
        !put(out.get(),ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,TYPE_INT32,
             characteristicKeys.data(),characteristicKeys.size()) ||
        !put(out.get(),ANDROID_REQUEST_AVAILABLE_DYNAMIC_RANGE_PROFILES_MAP,TYPE_INT64,profiles,3) ||
        !put(out.get(),ANDROID_REQUEST_RECOMMENDED_TEN_BIT_DYNAMIC_RANGE_PROFILE,TYPE_INT64,
             &recommended,1) ||
        !put(out.get(),ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,TYPE_INT32,
             sizes.data(),sizes.size()) ||
        !put(out.get(),ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,TYPE_INT64,
             minimum.data(),minimum.size()) ||
        !put(out.get(),ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,TYPE_INT64,
             stall.data(),stall.size()) || sort_camera_metadata(out.get())) return false;
    const size_t size=get_camera_metadata_size(out.get());
    bytes.resize(size);
    memcpy(bytes.data(),out.get(),size);
    return true;
}
} // namespace pdx217::hlg
