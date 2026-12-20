#pragma once

#include "HlgMetadata.h"
#include "HlgRouting.h"
#include "RawGainMap.h"
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <android/hardware/camera/device/3.5/types.h>
#include <array>
#include <string>

namespace pdx217::jpegr {
namespace ad = aidl::android::hardware::camera::device;
namespace hd = android::hardware::camera::device;
constexpr int kRawWidth=4032,kRawHeight=3024;
constexpr uint64_t kRead=3,kWrite=0x30,kCamera=0x20000;
constexpr int kRaw=0x20,kBlob=0x21,kJfif=0x101;
constexpr int kHiddenStart=0x50000000;

inline bool enabled() { return true; }
inline bool jpegR(const ad::Stream& s) {
    return int(s.format)==kBlob && s.dataSpace==decltype(s.dataSpace)::JPEG_R;
}
inline bool requested(const ad::StreamConfiguration& c) {
    return std::any_of(c.streams.begin(),c.streams.end(),jpegR);
}
inline bool sizeAllowed(int w,int h) {
    return (w==640&&h==480)||(w==1920&&h==1440)||(w==4032&&h==3024)||
           (w==4032&&h==2688)||(w==4032&&h==2268)||(w==3024&&h==3024);
}
struct Calibration {
    Sensor sensor{};
    std::array<float,3> forward{};
    float focal=0;
    std::array<int32_t,4> active{0,0,kRawWidth,kRawHeight};
    float maxZoom=5;
    std::string physicalId;
    bool requireResultIdentity=false;
    int partials=1;
    bool valid=false;
};

inline bool entry(camera_metadata_t* m,uint32_t tag,uint8_t type,size_t count,
                  camera_metadata_entry_t& e) {
    return !find_camera_metadata_entry(m,tag,&e)&&e.type==type&&e.count==count;
}
inline float rat(camera_metadata_rational_t r) {
    return r.denominator?float(r.numerator)/r.denominator:0;
}

template<class Bytes>
Calibration calibration(const Bytes& bytes) {
    Calibration c;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m) return c;
    camera_metadata_entry_t e{},caps{},sizes{};
    if(find_camera_metadata_entry(m.get(),ANDROID_REQUEST_AVAILABLE_CAPABILITIES,&caps)||
       caps.type!=TYPE_BYTE||
       std::find(caps.data.u8,caps.data.u8+caps.count,
                 ANDROID_REQUEST_AVAILABLE_CAPABILITIES_RAW)==caps.data.u8+caps.count||
       find_camera_metadata_entry(m.get(),ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,&sizes)||
       sizes.type!=TYPE_INT32||sizes.count%4) return c;
    bool raw=false;
    for(size_t i=0;i<sizes.count;i+=4)
        raw|=sizes.data.i32[i]==kRaw&&sizes.data.i32[i+1]==kRawWidth&&
             sizes.data.i32[i+2]==kRawHeight&&sizes.data.i32[i+3]==0;
    if(!raw||!entry(m.get(),ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,TYPE_BYTE,1,e))
        return c;
    switch(e.data.u8[0]) {
        case ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB:c.sensor.channels={0,1,1,2};break;
        case ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG:c.sensor.channels={1,0,2,1};break;
        case ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GBRG:c.sensor.channels={1,2,0,1};break;
        case ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_BGGR:c.sensor.channels={2,1,1,0};break;
        default:return c;
    }
    if(!entry(m.get(),ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,TYPE_INT32,4,e))return c;
    std::copy_n(e.data.i32,4,c.active.begin());
    // The Sony RAW stream contains the active area, excluding the sensor margins.
    if(c.active[0]<0||c.active[1]<0||c.active[2]!=kRawWidth||c.active[3]!=kRawHeight||
       (c.active[0]&1)||(c.active[1]&1))return c;
    if(entry(m.get(),ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,TYPE_FLOAT,1,e))
        c.maxZoom=e.data.f[0];
    if(!entry(m.get(),ANDROID_SENSOR_INFO_WHITE_LEVEL,TYPE_INT32,1,e)) return c;
    c.sensor.white=e.data.i32[0];
    if(!entry(m.get(),ANDROID_SENSOR_BLACK_LEVEL_PATTERN,TYPE_INT32,4,e)) return c;
    for(int i=0;i<4;++i)c.sensor.black[i]=e.data.i32[i];
    if(!entry(m.get(),ANDROID_SENSOR_FORWARD_MATRIX1,TYPE_RATIONAL,9,e)) return c;
    for(int i=0;i<3;++i)c.forward[i]=rat(e.data.r[3+i]);
    if(!entry(m.get(),ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,TYPE_FLOAT,1,e)) return c;
    c.focal=e.data.f[0];
    if(entry(m.get(),ANDROID_REQUEST_PARTIAL_RESULT_COUNT,TYPE_INT32,1,e))
        c.partials=e.data.i32[0];
    c.sensor.width=kRawWidth;c.sensor.height=kRawHeight;
    c.valid=std::isfinite(c.focal)&&c.focal>0&&c.partials>0&&
            std::isfinite(c.maxZoom)&&c.maxZoom>=1&&c.sensor.white>0&&c.sensor.white<=65535;
    for(float b:c.sensor.black)c.valid&=std::isfinite(b)&&b>=0&&b<c.sensor.white;
    for(float v:c.forward)c.valid&=std::isfinite(v)&&std::abs(v)<=8;
    c.valid&=std::abs(c.forward[0])+std::abs(c.forward[1])+std::abs(c.forward[2])>0;
    return c;
}

inline bool sameFocal(float a,float b) {
    return std::isfinite(a)&&std::isfinite(b)&&a>0&&b>0&&std::abs(a-b)<=.02f;
}
inline const Calibration* byFocal(const std::vector<Calibration>& bank,float focal) {
    const Calibration* found=nullptr;
    for(const auto& c:bank)if(c.valid&&sameFocal(c.focal,focal)) {
        if(found)return nullptr;
        found=&c;
    }
    return found;
}
inline bool matchesSensor(const Calibration& c,const std::string& activeId,float reportedFocal) {
    return c.valid&&sameFocal(c.focal,reportedFocal)&&
           (activeId.empty()||c.physicalId.empty()||activeId==c.physicalId);
}
inline bool localCrop(const Calibration& c,std::array<int32_t,4>& crop) {
    const int64_t x=int64_t(crop[0])-c.active[0],y=int64_t(crop[1])-c.active[1];
    if(x<0||y<0||crop[2]<32||crop[3]<32||
       x+crop[2]>c.sensor.width||y+crop[3]>c.sensor.height)return false;
    crop[0]=int32_t(x);crop[1]=int32_t(y);
    return true;
}
template<class Bytes>
std::vector<std::string> physicalIds(const Bytes& bytes) {
    std::vector<std::string> ids;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    camera_metadata_entry_t e{};
    if(!m||find_camera_metadata_entry(m.get(),ANDROID_LOGICAL_MULTI_CAMERA_PHYSICAL_IDS,&e)||
       e.type!=TYPE_BYTE||!e.count||e.count>128)return ids;
    size_t start=0;
    for(size_t i=0;i<e.count;++i)if(e.data.u8[i]==0) {
        if(i==start)return {};
        std::string id(reinterpret_cast<const char*>(e.data.u8+start),i-start);
        if(std::find(ids.begin(),ids.end(),id)!=ids.end())return {};
        ids.push_back(std::move(id));start=i+1;
    }
    if(start!=e.count)return {};
    return ids;
}
template<class Bytes>
float sessionFocal(const Bytes& bytes,float fallback) {
    if(!bytes.size())return fallback;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return 0;
    camera_metadata_entry_t e{};
    if(!find_camera_metadata_entry(m.get(),hlg::kSonyFocalLength,&e))
        return e.type==TYPE_FLOAT&&e.count==1?e.data.f[0]:0;
    if(!find_camera_metadata_entry(m.get(),ANDROID_LENS_FOCAL_LENGTH,&e))
        return e.type==TYPE_FLOAT&&e.count==1?e.data.f[0]:0;
    return fallback;
}
template<class Bytes>
bool fixedSession(const Bytes& bytes) {
    if(!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    camera_metadata_entry_t e{};
    if(find_camera_metadata_entry(m.get(),0x80070000,&e))return true;
    return e.type==TYPE_BYTE&&e.count==1&&e.data.u8[0]==0;
}
template<class Bytes>
Calibration sessionCalibration(const Calibration& base,const std::vector<Calibration>& bank,
                               const Bytes& bytes,bool logical) {
    if(!base.valid)return {};
    const float focal=sessionFocal(bytes,base.focal);
    if(!sameFocal(base.focal,focal)) {
        if(!logical||!fixedSession(bytes))return {};
        const auto* selected=byFocal(bank,focal);
        if(!selected||selected->physicalId.empty())return {};
        auto c=*selected;
        c.partials=base.partials;
        c.requireResultIdentity=true;
        return c;
    }
    if(logical&&!fixedSession(bytes))return {};
    return base;
}
template<class Bytes>
bool advertise(Bytes& bytes) {
    if(!calibration(bytes).valid) return false;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    camera_metadata_entry_t sizes{},mins{},stalls{},keys{},e{};
    if(!m||!find_camera_metadata_entry(m.get(),ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS,&e)||
       find_camera_metadata_entry(m.get(),ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,&sizes)||
       find_camera_metadata_entry(m.get(),ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,&mins)||
       find_camera_metadata_entry(m.get(),ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,&stalls)||
       find_camera_metadata_entry(m.get(),ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,&keys)||
       sizes.type!=TYPE_INT32||mins.type!=TYPE_INT64||stalls.type!=TYPE_INT64||keys.type!=TYPE_INT32||
       sizes.count%4||mins.count%4||stalls.count%4)return false;
    std::vector<int32_t> configs,characteristic(keys.data.i32,keys.data.i32+keys.count);
    std::vector<int64_t> minimum,stall;
    auto duration=[](const camera_metadata_entry_t& entries,int w,int h)->int64_t{
        for(size_t i=0;i<entries.count;i+=4)
            if(entries.data.i64[i]==kBlob&&entries.data.i64[i+1]==w&&entries.data.i64[i+2]==h)
                return entries.data.i64[i+3];
        return -1;
    };
    for(size_t i=0;i<sizes.count;i+=4) {
        const int* p=sizes.data.i32+i;
        if(p[0]!=kBlob||p[3]!=0||!sizeAllowed(p[1],p[2]))continue;
        const int64_t min=duration(mins,p[1],p[2]),s=duration(stalls,p[1],p[2]);
        if(min<0||s<0)continue;
        configs.insert(configs.end(),p,p+4);
        minimum.insert(minimum.end(),{kBlob,p[1],p[2],std::max<int64_t>(min,33333334)});
        stall.insert(stall.end(),{kBlob,p[1],p[2],s+2000000000LL});
    }
    if(configs.empty())return false;
    for(int32_t tag:{ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS,
                    ANDROID_JPEGR_AVAILABLE_JPEG_R_MIN_FRAME_DURATIONS,
                    ANDROID_JPEGR_AVAILABLE_JPEG_R_STALL_DURATIONS})
        if(std::find(characteristic.begin(),characteristic.end(),tag)==characteristic.end())
            characteristic.push_back(tag);
    hlg::Metadata out(allocate_camera_metadata(get_camera_metadata_entry_count(m.get())+3,
        get_camera_metadata_data_count(m.get())+4096),free_camera_metadata);
    if(!out||append_camera_metadata(out.get(),m.get())||
       !hlg::put(out.get(),ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS,TYPE_INT32,configs.data(),configs.size())||
       !hlg::put(out.get(),ANDROID_JPEGR_AVAILABLE_JPEG_R_MIN_FRAME_DURATIONS,TYPE_INT64,minimum.data(),minimum.size())||
       !hlg::put(out.get(),ANDROID_JPEGR_AVAILABLE_JPEG_R_STALL_DURATIONS,TYPE_INT64,stall.data(),stall.size())||
       !hlg::put(out.get(),ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,TYPE_INT32,characteristic.data(),characteristic.size())||
       sort_camera_metadata(out.get()))return false;
    bytes.resize(get_camera_metadata_size(out.get()));memcpy(bytes.data(),out.get(),bytes.size());
    return true;
}

struct Route {
    int32_t jpeg=-1,raw=-1;
    int width=0,height=0,capacity=0;
    bool sharedRaw=false;
    bool active()const{return jpeg>=0;}
};

// Retain the public JPEG buffer and add one private RAW stream to the native configuration.
inline bool route(const ad::StreamConfiguration& c,hd::V3_5::StreamConfiguration& out,
                  int32_t rawId,bool query,Route& r) {
    if(!requested(c))return true;
    if(c.streams.size()>4||int(c.operationMode)!=0||hlg::requested(c)) return false;
    int32_t publicRaw=-1;
    for(size_t i=0;i<c.streams.size();++i) {
        const auto& s=c.streams[i];
        if(s.id<0||s.id>=kHiddenStart||int(s.streamType)!=0||
           !s.physicalCameraId.empty()||int64_t(s.dynamicRangeProfile)!=1||
           int(s.rotation)!=0||(uint64_t(s.usage)&0x4000))return false;
        if(jpegR(s)) {
            if(r.active()||!sizeAllowed(s.width,s.height)||(!query&&s.bufferSize<4096))
                return false;
            r={s.id,rawId,s.width,s.height,s.bufferSize};
            auto& native=out.v3_4.streams[i].v3_2;
            native.dataSpace=kJfif;
            native.usage|=kRead|kWrite;
        } else if(int(s.format)==kRaw) {
            if(publicRaw>=0||s.width!=kRawWidth||s.height!=kRawHeight)return false;
            publicRaw=s.id;
            out.v3_4.streams[i].v3_2.usage|=kRead;
        } else if(int(s.format)!=0x22&&int(s.format)!=0x23)return false;
    }
    if(publicRaw>=0) {
        r.raw=publicRaw;
        r.sharedRaw=true;
        return true;
    }
    auto& streams=out.v3_4.streams;
    streams.resize(streams.size()+1);
    auto& raw=streams[streams.size()-1];
    raw={};
    raw.v3_2.id=rawId;
    raw.v3_2.streamType=static_cast<decltype(raw.v3_2.streamType)>(0);
    raw.v3_2.width=kRawWidth;raw.v3_2.height=kRawHeight;
    raw.v3_2.format=static_cast<decltype(raw.v3_2.format)>(kRaw);
    raw.v3_2.usage=kRead;
    raw.v3_2.dataSpace=static_cast<uint32_t>(decltype(ad::Stream{}.dataSpace)::ARBITRARY); // Arbitrary RAW samples use the native RAW dataspace.
    return true;
}
} // namespace pdx217::jpegr
