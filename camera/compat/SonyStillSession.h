#pragma once

#include "HlgMetadata.h"
#include <cmath>
#include <array>

namespace pdx217::still {

inline float defaultFocalLength(const void* data, size_t bytes) {
    auto metadata = hlg::readMetadata(data, bytes);
    camera_metadata_entry_t focal{};
    if (!metadata ||
        find_camera_metadata_entry(metadata.get(), ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &focal) ||
        focal.type != TYPE_FLOAT || focal.count != 1 ||
        !std::isfinite(focal.data.f[0]) || focal.data.f[0] <= 0)
        return 0;
    return focal.data.f[0];
}

struct ZoomGeometry {
    std::array<int32_t,4> active{};
    float maxZoom=1;
    int32_t partials=1;
    bool valid=false;
};
inline ZoomGeometry zoomGeometry(const void* data,size_t bytes) {
    ZoomGeometry g;
    auto m=hlg::readMetadata(data,bytes);
    camera_metadata_entry_t e{};
    if(!m||find_camera_metadata_entry(m.get(),ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,&e)||
       e.type!=TYPE_INT32||e.count!=4)return g;
    std::copy_n(e.data.i32,4,g.active.begin());
    if(find_camera_metadata_entry(m.get(),ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,&e)||
       e.type!=TYPE_FLOAT||e.count!=1)return g;
    g.maxZoom=e.data.f[0];
    if(!find_camera_metadata_entry(m.get(),ANDROID_REQUEST_PARTIAL_RESULT_COUNT,&e)&&
       e.type==TYPE_INT32&&e.count==1)g.partials=e.data.i32[0];
    g.valid=g.active[0]>=0&&g.active[1]>=0&&g.active[2]>0&&g.active[3]>0&&
        std::isfinite(g.maxZoom)&&g.maxZoom>=1&&g.partials>0;
    return g;
}
struct ZoomTranslation {
    std::array<int32_t,4> nativeCrop{},clientCrop{};
    float ratio=1;
    float nativeFocal=0;
    std::array<int32_t,2> nativeOrigin{};
    bool active=false;
    bool legacy=false;
};

template<class Bytes>
bool restoreFixedZoom(Bytes& bytes,const ZoomTranslation& z) {
    if(!z.active||!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    camera_metadata_entry_t crop{},ratio{};
    if(find_camera_metadata_entry(m.get(),ANDROID_SCALER_CROP_REGION,&crop)||
       crop.type!=TYPE_INT32||crop.count!=4)return true;
    const bool haveRatio=!find_camera_metadata_entry(m.get(),ANDROID_CONTROL_ZOOM_RATIO,&ratio);
    if(haveRatio&&(ratio.type!=TYPE_FLOAT||ratio.count!=1))return true;
    if(z.nativeFocal>0) {
        camera_metadata_entry_t focal{};
        if(find_camera_metadata_entry(m.get(),ANDROID_LENS_FOCAL_LENGTH,&focal)||
           focal.type!=TYPE_FLOAT||focal.count!=1||std::abs(focal.data.f[0]-z.nativeFocal)>.02f)return true;
    } else if(!haveRatio)return true;
    // The Sony HAL can return either local or sensor-origin crop coordinates.
    // Compare both origins, but require matching size and center.
    if(std::abs(int64_t(crop.data.i32[2])-z.nativeCrop[2])>2||
       std::abs(int64_t(crop.data.i32[3])-z.nativeCrop[3])>2)return true;
    bool local=true,absolute=true;
    for(size_t i=0;i<2;++i) {
        const int64_t delta=int64_t(crop.data.i32[i])-z.nativeCrop[i];
        local&=std::abs(delta)<=2;
        absolute&=std::abs(delta-z.nativeOrigin[i])<=2;
    }
    if(!local&&!absolute)return true;
    if(haveRatio&&std::abs(ratio.data.f[0]-1)>0.001f)return true;
    if(!haveRatio) {
        hlg::Metadata out(allocate_camera_metadata(get_camera_metadata_entry_count(m.get())+1,
                          get_camera_metadata_data_count(m.get())+16),free_camera_metadata);
        if(!out||append_camera_metadata(out.get(),m.get()))return false;
        m=std::move(out);
    }
    if(!hlg::put(m.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,&z.ratio,1)||
       !hlg::put(m.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,z.clientCrop.data(),4))return false;
    bytes.resize(get_camera_metadata_size(m.get()));
    memcpy(bytes.data(),m.get(),bytes.size());
    return true;
}

template<class Bytes>
bool completeFocalLength(Bytes& bytes, float fallback, bool& repaired, bool log = true) {
    repaired = false;
    if (!bytes.size()) return true;
    auto original = hlg::readMetadata(bytes.data(), bytes.size());
    if (!original) return false;
    camera_metadata_entry_t vague{}, focal{}, standard{};
    if (find_camera_metadata_entry(original.get(), hlg::kVagueControl, &vague) ||
        vague.type != TYPE_BYTE || vague.count != 1 || vague.data.u8[0] != 1)
        return true;

    const bool haveFocal = !find_camera_metadata_entry(original.get(), hlg::kSonyFocalLength, &focal);
    const bool haveStandard = !find_camera_metadata_entry(original.get(), ANDROID_LENS_FOCAL_LENGTH, &standard);
    if (log) ALOGI("Still session: vague=1 SonyFocal=%g standardFocal=%g defaultFocal=%g",
          haveFocal && focal.type == TYPE_FLOAT && focal.count == 1 ? focal.data.f[0] : -1.,
          haveStandard && standard.type == TYPE_FLOAT && standard.count == 1 ? standard.data.f[0] : -1.,
          fallback);
    // Preserve native clients' explicit focal-length selection.
    if (haveFocal) return focal.type == TYPE_FLOAT && focal.count == 1 &&
                          std::isfinite(focal.data.f[0]) && focal.data.f[0] > 0;

    // The logical rear camera exposes its main lens as the standard initial focal length.
    // Do not invent a value when the backend did not advertise an unambiguous default.
    if (!std::isfinite(fallback) || fallback <= 0 || !hlg::ensureVendorOps()) return false;
    if (haveStandard && (standard.type != TYPE_FLOAT || standard.count != 1 ||
        !std::isfinite(standard.data.f[0]) || std::abs(standard.data.f[0] - fallback) > 0.001f)) {
        ALOGW("Still session: ambiguous focal selection; refusing unsafe native configure");
        return false;
    }
    hlg::Metadata out(allocate_camera_metadata(get_camera_metadata_entry_count(original.get()) + 1,
                 get_camera_metadata_data_count(original.get()) + 16), free_camera_metadata);
    if (!out || append_camera_metadata(out.get(), original.get()) ||
        !hlg::put(out.get(), hlg::kSonyFocalLength, TYPE_FLOAT, &fallback, 1) ||
        sort_camera_metadata(out.get())) return false;
    bytes.resize(get_camera_metadata_size(out.get()));
    memcpy(bytes.data(), out.get(), bytes.size());
    repaired = true;
    if (log) ALOGI("Still session: supplied missing Sony focalLength=%g", fallback);
    return true;
}


template<class Bytes>
bool normalizeObjectSelectArea(Bytes& bytes, bool log, bool mainRear, bool distortionSupported=false) {
    if (!bytes.size()) return true;
    auto metadata = hlg::readMetadata(bytes.data(), bytes.size());
    if (!metadata) return false;
    camera_metadata_entry_t e{};
    if (find_camera_metadata_entry(metadata.get(), 0x80000001, &e)
            || e.type != TYPE_INT32 || e.count != 5) return true;
    const int32_t area[4] = {e.data.i32[0], e.data.i32[1], e.data.i32[2], e.data.i32[3]};
    if (update_camera_metadata_entry(metadata.get(), e.index, area, 4, nullptr))
        return false;

    camera_metadata_entry_t scene{}, usecase{};
    if (!find_camera_metadata_entry(metadata.get(), 0x80000005, &scene) &&
        scene.type == TYPE_BYTE && scene.count == 1 && scene.data.u8[0] <= 1 &&
        !find_camera_metadata_entry(metadata.get(), hlg::kUsecase, &usecase) &&
        usecase.type == TYPE_BYTE && usecase.count == 1 && (usecase.data.u8[0] == 1 || usecase.data.u8[0] == 2)) {
        // Complete omitted legacy photo/video controls without overriding explicit values.
        const uint8_t condition = scene.data.u8[0], zero = 0, distortion = (mainRear || distortionSupported) ? 1 : 0;
        const float bokeh = 0.5f;
        if (!hlg::ensureVendorOps()) return false;
        hlg::Metadata out(allocate_camera_metadata(
                get_camera_metadata_entry_count(metadata.get()) + 5,
                get_camera_metadata_data_count(metadata.get()) + 64), free_camera_metadata);
        if (!out || append_camera_metadata(out.get(), metadata.get())) return false;
        auto missing = [&](uint32_t tag, uint8_t type, const void* value) {
            camera_metadata_entry_t existing{};
            return !find_camera_metadata_entry(out.get(), tag, &existing) ||
                   hlg::put(out.get(), tag, type, value, 1);
        };
        if (!missing(0x80000006, TYPE_BYTE, &condition) ||
            !missing(0x80000004, TYPE_BYTE, &zero) ||
            !missing(0x8001000b, TYPE_BYTE, &distortion) ||
            !missing(0x8001000c, TYPE_BYTE, &zero) ||
            (mainRear && !missing(0x80070001, TYPE_FLOAT, &bokeh)) ||
            sort_camera_metadata(out.get())) return false;
        metadata = std::move(out);
        if (log) ALOGI("Still request: legacy photo/video controls completed");
    }
    if (log) ALOGI("Still request: objectSelectTriggerArea normalized 5 -> 4");
    bytes.resize(get_camera_metadata_size(metadata.get()));
    memcpy(bytes.data(), metadata.get(), bytes.size());
    return true;
}

} // namespace pdx217::still
