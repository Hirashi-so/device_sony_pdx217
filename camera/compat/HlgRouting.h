#pragma once

#include "HlgMetadata.h"
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <aidl/android/hardware/camera/device/HalStream.h>
#include <android/hardware/camera/device/3.5/types.h>
#include <sys/system_properties.h>
#include <cstring>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace pdx217::hlg {
namespace ad = aidl::android::hardware::camera::device;
namespace hd = android::hardware::camera::device;

constexpr uint32_t kTp10 = 0x7fa30c09;
constexpr uint32_t kP010 = 0x36;
constexpr uint32_t kPrivate = 0x22;
constexpr uint32_t kHlgDataSpace = 0x12060000;
constexpr uint64_t kBackendUsage = 0x900;
constexpr uint64_t kEncoderUsage = 0x40010000;
constexpr uint64_t kVideoEncoder = 0x10000;
constexpr uint64_t kProtected = 0x4000;

inline bool property(const char* name, bool fallback = false) {
    char value[PROP_VALUE_MAX]{};
    return __system_property_get(name,value)>0 ? !strcmp(value,"1") : fallback;
}
// Keep the validated physical camera as the default; other cameras require an explicit opt-in.
inline bool cameraAllowed(const std::string& name) {
    constexpr char prefix[] = "device@3.5/internal/";
    constexpr size_t prefixSize = sizeof(prefix)-1;
    if (name.size()!=prefixSize+1 || name.compare(0,prefixSize,prefix)!=0 ||
        name.back()<'0' || name.back()>'4') return false;
    char value[PROP_VALUE_MAX]{};
    unsigned long mask=4;
    if (__system_property_get("vendor.camera.pdx217.hlg_camera_mask",value)>0) {
        char* end=nullptr;
        if (value[0]<'0' || value[0]>'9') return false;
        mask=std::strtoul(value,&end,0);
        if (end==value || *end || mask>31) return false;
    }
    return (mask & (1ul << (name.back()-'0')))!=0;
}
inline bool requested(const ad::StreamConfiguration& config) {
    for (const auto& s : config.streams)
        if (static_cast<int64_t>(s.dynamicRangeProfile) != 1) return true;
    return false;
}
inline bool recordSizeAllowed(int32_t width,int32_t height) {
    return (height==1080 && (width==1920 || width==2520)) ||
           (width==3840 && (height==2160 || height==1644)) ||
           (height==720 && (width==1280 || width==1680));
}
inline bool previewSizeAllowed(int32_t width,int32_t height) {
    // These PRIVATE sizes occur in the original Sony rear-camera stream maps.
    return recordSizeAllowed(width,height) ||
           (width==1920 && height==1440) ||
           (width==2160 && height==2160) ||
           (width==1080 && height==1080) ||
           (height==720 && (width==1080 || width==960 || width==720)) ||
           (width==640 && height==480) ||
           (width==320 && height==240) ||
           (width==176 && height==144);
}
inline bool sameClientStream(const ad::Stream& a,const ad::Stream& b) {
    return a.id==b.id && a.width==b.width && a.height==b.height &&
           a.format==b.format && a.dataSpace==b.dataSpace && a.usage==b.usage &&
           a.dynamicRangeProfile==b.dynamicRangeProfile && a.streamType==b.streamType &&
           a.rotation==b.rotation && a.useCase==b.useCase &&
           a.physicalCameraId==b.physicalCameraId && a.groupId==b.groupId &&
           a.bufferSize==b.bufferSize && a.sensorPixelModesUsed==b.sensorPixelModesUsed;
}
inline bool encoder(const ad::Stream& s) {
    return (static_cast<uint64_t>(s.usage)&kVideoEncoder)!=0;
}
inline bool nativeEncoder(const ad::Stream& s) {
    return encoder(s) && static_cast<uint32_t>(s.format)==kPrivate &&
           !property("vendor.camera.pdx217.hlg_encoder_p010");
}
inline uint64_t backendUsage(const ad::Stream& s) {
    return encoder(s) ? kEncoderUsage : kBackendUsage;
}
inline bool compatibleDataspace(const ad::Stream& s) {
    const auto ds=static_cast<uint32_t>(s.dataSpace);
    if (ds==kHlgDataSpace) return true;
    // A SurfaceView/SurfaceTexture may report its default SDR or unspecified dataspace.
    // Only PRIVATE display outputs can be overridden to the requested HLG profile.
    if (encoder(s) || static_cast<uint32_t>(s.format)!=kPrivate ||
        !(static_cast<uint64_t>(s.usage)&kBackendUsage)) return false;
    return ds==0 || ds==0x201 || ds==0x8810000 || ds==0x10c10000;
}

inline bool eligible(const ad::StreamConfiguration& config) {
    if (config.streams.empty() || config.streams.size()>2 ||
        config.multiResolutionInputImage ||
        static_cast<int32_t>(config.operationMode)!=0) {
        ALOGW("HLG10 reject: count=%zu multiResolution=%d mode=%d",config.streams.size(),
              int(config.multiResolutionInputImage),int(config.operationMode));
        return false;
    }
    unsigned previews=0, encoders=0;
    std::set<int32_t> ids;
    for (const auto& s:config.streams) {
        ALOGI("HLG10 client: id=%d %dx%d format=0x%x ds=0x%x usage=0x%llx profile=%lld "
              "type=%d rotate=%d useCase=%lld group=%d physical=%s bufferSize=%lld",
              s.id,s.width,s.height,unsigned(s.format),unsigned(s.dataSpace),
              static_cast<unsigned long long>(s.usage),
              static_cast<long long>(s.dynamicRangeProfile),int(s.streamType),int(s.rotation),
              static_cast<long long>(s.useCase),s.groupId,s.physicalCameraId.c_str(),
              static_cast<long long>(s.bufferSize));
        if (s.id<0 || !ids.insert(s.id).second ||
            static_cast<int32_t>(s.rotation)!=0 ||
            static_cast<int64_t>(s.dynamicRangeProfile)!=2 ||
            (static_cast<uint32_t>(s.format)!=kP010 &&
             static_cast<uint32_t>(s.format)!=kPrivate) ||
            static_cast<int32_t>(s.streamType)!=0 ||
            static_cast<int64_t>(s.useCase)!=0 || s.groupId!=-1 ||
            !s.physicalCameraId.empty() || s.bufferSize!=0 ||
            (static_cast<uint64_t>(s.usage)&kProtected)!=0 ||
            !compatibleDataspace(s) ||
            !(encoder(s) ? recordSizeAllowed(s.width,s.height)
                         : previewSizeAllowed(s.width,s.height))) {
            ALOGW("HLG10 reject: unsupported client stream id=%d",s.id);
            return false;
        }
        if (encoder(s)) ++encoders; else ++previews;
    }
    if (previews>1 || encoders>1) {
        ALOGW("HLG10 reject: multiple streams for the same backend role");
        return false;
    }
    return true;
}

// Capability queries have no allocated stream IDs. Keep real session checks strict.
inline ad::StreamConfiguration queryConfig(const ad::StreamConfiguration& config) {
    auto normalized=config;
    for (size_t i=0;i<normalized.streams.size();++i)
        normalized.streams[i].id=static_cast<int32_t>(i);
    return normalized;
}

// Only the exact native PRIV preview/encoder combinations measured on this firmware
// may override a legacy query that reports unsupported.
inline bool verifiedQueryPair(const ad::StreamConfiguration& config,int32_t cameraId) {
    if (cameraId!=0 && cameraId!=2 && cameraId!=3 && cameraId!=4) return false;
    if (config.streams.size()!=2 || !eligible(config)) return false;
    if (!config.sessionParams.metadata.empty()) {
        auto settings=readMetadata(config.sessionParams.metadata.data(),
                                   config.sessionParams.metadata.size());
        if (!settings || get_camera_metadata_entry_count(settings.get())!=0) return false;
    }
    const ad::Stream *preview=nullptr,*record=nullptr;
    for (const auto& s:config.streams) {
        if (static_cast<uint32_t>(s.format)!=kPrivate) return false;
        if (encoder(s)) {
            if (static_cast<uint64_t>(s.usage)!=kEncoderUsage ||
                static_cast<uint32_t>(s.dataSpace)!=kHlgDataSpace || !nativeEncoder(s)) return false;
            record=&s;
        } else {
            if (static_cast<uint64_t>(s.usage)!=kBackendUsage ||
                static_cast<uint32_t>(s.dataSpace)!=0) return false;
            preview=&s;
        }
    }
    if (!preview || !record || preview->height!=1080) return false;
    if (record->width==1920 && record->height==1080) return preview->width==1920;
    if (record->width==2520 && record->height==1080)
        return cameraId!=2 && preview->width==2520;
    if (record->width==3840 && record->height==2160) return preview->width==1920;
    if (record->width==3840 && record->height==1644) return preview->width==2520;
    return false;
}

inline bool applySession(const ad::StreamConfiguration& publicConfig,
                         hd::V3_5::StreamConfiguration& translated) {
    if (publicConfig.streams.size()!=translated.v3_4.streams.size()) return false;
    if (!translate(translated.v3_4.sessionParams,true)) {
        ALOGE("HLG10 reject: cannot translate session metadata");
        return false;
    }
    auto& streams=translated.v3_4.streams;
    // Sony needs a preview and an encoder role even for a single public output.
    if (streams.size()==1) {
        const auto original=streams[0];
        streams.resize(2);
        streams[0]=original;
        streams[1]=original;
        streams[1].v3_2.id=original.v3_2.id==0 ? 1 : 0;
        // A display-only size may not be a valid Sony video encoder size.
        if (!encoder(publicConfig.streams[0]) &&
            !recordSizeAllowed(publicConfig.streams[0].width,publicConfig.streams[0].height)) {
            streams[1].v3_2.width=1920;
            streams[1].v3_2.height=1080;
        }
    }
    for (size_t i=0;i<streams.size();++i) {
        auto& b=streams[i].v3_2;
        const bool record=i<publicConfig.streams.size()
                ? encoder(publicConfig.streams[i]) : !encoder(publicConfig.streams[0]);
        b.format=static_cast<decltype(b.format)>(kPrivate);
        b.usage=record ? kEncoderUsage : kBackendUsage;
        b.dataSpace=record ? kHlgDataSpace : 0;
        ALOGI("HLG10 route: id=%d %ux%u role=%s public=%d usage=0x%llx ds=0x%x",
              b.id,unsigned(b.width),unsigned(b.height),record?"encoder":"preview",
              int(i<publicConfig.streams.size()),static_cast<unsigned long long>(b.usage),
              unsigned(b.dataSpace));
    }
    return true;
}

inline bool selectPublic(const ad::StreamConfiguration& publicConfig,
                         const hd::V3_5::StreamConfiguration& config,
                         std::vector<ad::HalStream>& out) {
    if (config.v3_4.streams.size()!=2 || out.size()!=2) return false;
    std::set<int32_t> found;
    for (const auto& h:out) {
        ALOGI("HLG10 pair: HAL id=%d format=0x%x dataspace=0x%x producer=0x%llx max=%d",
              h.id,unsigned(h.overrideFormat),unsigned(h.overrideDataSpace),
              static_cast<unsigned long long>(h.producerUsage),h.maxBuffers);
        if (!found.insert(h.id).second) return false;
    }
    for (const auto& s:config.v3_4.streams)
        if (!found.count(s.v3_2.id)) return false;
    std::vector<ad::HalStream> visible;
    for (const auto& s:publicConfig.streams) {
        bool matched=false;
        for (const auto& h:out) {
            if (h.id!=s.id) continue;
            if (static_cast<uint32_t>(h.overrideFormat)!=kTp10 ||
                static_cast<uint32_t>(h.overrideDataSpace)!=kHlgDataSpace ||
                h.maxBuffers<1 || h.maxBuffers>16 ||
                (static_cast<uint64_t>(h.producerUsage)&kProtected)) return false;
            visible.push_back(h);
            matched=true;
            break;
        }
        if (!matched) return false;
    }
    out.swap(visible);
    return true;
}
} // namespace pdx217::hlg
