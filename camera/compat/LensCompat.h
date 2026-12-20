#pragma once
#include "SonyStillSession.h"
#include <initializer_list>

namespace pdx217::lens {
constexpr uint32_t kOptical = 0x8002ff00;
constexpr uint32_t kBokeh = 0x8007ff00;
constexpr uint32_t kFocals = 0x80040001;
constexpr uint32_t kMode = 0x80070000;
constexpr uint32_t kModes = 0x80070002;
constexpr uint32_t kBokehFocals = 0x80070004;
constexpr uint32_t kDistortion = 0x8001000b;
constexpr uint32_t kDistortionModes = 0x80010026;
constexpr float kFocal[] = {2.67f,6.64f,6.96f};
constexpr float kRatio[] = {16.f/24.f,1.f,50.f/24.f};

inline bool get(camera_metadata_t* m,uint32_t tag,uint8_t type,size_t count,camera_metadata_entry_t& e) {
    return m && !find_camera_metadata_entry(m,tag,&e) && e.type==type && e.count==count;
}
inline bool hasByte(camera_metadata_t* m,uint32_t tag,uint8_t value) {
    camera_metadata_entry_t e{};
    return m&&!find_camera_metadata_entry(m,tag,&e)&&e.type==TYPE_BYTE&&
           std::find(e.data.u8,e.data.u8+e.count,value)!=e.data.u8+e.count;
}
inline bool closeFocal(float a,float b) { return std::isfinite(a)&&std::abs(a-b)<.02f; }
inline int physicalIndex(camera_metadata_t* m) {
    camera_metadata_entry_t v{},f{},zoom{};
    if(!get(m,kFocals,TYPE_FLOAT,1,v)||
       !get(m,ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,TYPE_FLOAT,1,f)||
       !closeFocal(v.data.f[0],f.data.f[0])||
       !get(m,ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,TYPE_FLOAT,1,zoom)||
       zoom.data.f[0]<5.f)return -1;
    for(int i=0;i<3;++i)if(closeFocal(f.data.f[0],kFocal[i]))return i;
    return -1;
}
inline bool rearProfile(camera_metadata_t* m) {
    camera_metadata_entry_t e{};
    if(!get(m,kFocals,TYPE_FLOAT,3,e)||!hasByte(m,kModes,0))return false;
    for(size_t i=0;i<3;++i)if(!closeFocal(e.data.f[i],kFocal[i]))return false;
    return get(m,ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,TYPE_FLOAT,1,e)&&e.data.f[0]>=5.f;
}
inline bool distortionProfile(camera_metadata_t* m) {
    camera_metadata_entry_t e{};
    return hasByte(m,kDistortionModes,1)&&
           get(m,ANDROID_DISTORTION_CORRECTION_AVAILABLE_MODES,TYPE_BYTE,1,e)&&e.data.u8[0]==0&&
           get(m,ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,TYPE_INT32,4,e)&&
           get(m,ANDROID_LENS_INTRINSIC_CALIBRATION,TYPE_FLOAT,5,e)&&
           get(m,ANDROID_LENS_DISTORTION,TYPE_FLOAT,5,e);
}
inline hlg::Metadata expand(camera_metadata_t* m,size_t entries=12,size_t bytes=512) {
    hlg::Metadata out(allocate_camera_metadata(get_camera_metadata_entry_count(m)+entries,
                      get_camera_metadata_data_count(m)+bytes),free_camera_metadata);
    if(!out||append_camera_metadata(out.get(),m))out.reset();
    return out;
}
template<class Bytes>
bool save(Bytes& bytes,camera_metadata_t* m) {
    if(sort_camera_metadata(m))return false;
    bytes.resize(get_camera_metadata_size(m));
    memcpy(bytes.data(),m,bytes.size());
    return true;
}
template<class Bytes>
bool defaultZoom(Bytes& bytes) {
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    camera_metadata_entry_t e{};
    if(get(m.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,1,e))return true;
    auto out=expand(m.get());
    const float ratio=1.f;
    return out&&hlg::put(out.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,&ratio,1)&&save(bytes,out.get());
}
template<class Bytes>
bool equal(const Bytes& a,const Bytes& b) {
    auto x=hlg::readMetadata(a.data(),a.size()),y=hlg::readMetadata(b.data(),b.size());
    if(!x||!y||get_camera_metadata_entry_count(x.get())!=get_camera_metadata_entry_count(y.get()))return false;
    for(size_t i=0;i<get_camera_metadata_entry_count(x.get());++i) {
        camera_metadata_entry_t e{},f{};
        if(get_camera_metadata_entry(x.get(),i,&e)||find_camera_metadata_entry(y.get(),e.tag,&f)||
           e.type!=f.type||e.count!=f.count||
           memcmp(e.data.u8,f.data.u8,e.count*camera_metadata_type_size[e.type]))return false;
    }
    return true;
}
inline bool addKeys(camera_metadata_t* m,uint32_t list,std::initializer_list<uint32_t> keys) {
    camera_metadata_entry_t e{};
    std::vector<int32_t> values;
    if(!find_camera_metadata_entry(m,list,&e)) {
        if(e.type!=TYPE_INT32)return false;
        values.assign(e.data.i32,e.data.i32+e.count);
    }
    for(uint32_t key:keys)if(std::find(values.begin(),values.end(),int32_t(key))==values.end())
        values.push_back(int32_t(key));
    return hlg::put(m,list,TYPE_INT32,values.data(),values.size());
}
template<class Bytes>
bool advertise(Bytes& bytes,bool logical,bool routeReady,bool aliasesReady=true) {
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    const bool rear=aliasesReady&&logical&&routeReady&&rearProfile(m.get());
    const bool distortion=distortionProfile(m.get());
    camera_metadata_entry_t vendorFocal{},standardFocal{},optical{};
    const bool fixed=aliasesReady&&!logical&&get(m.get(),kFocals,TYPE_FLOAT,1,vendorFocal)&&
        get(m.get(),ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,TYPE_FLOAT,1,standardFocal)&&
        closeFocal(vendorFocal.data.f[0],standardFocal.data.f[0])&&
        find_camera_metadata_entry(m.get(),kOptical,&optical);
    const int physical=aliasesReady&&!logical?physicalIndex(m.get()):-1;
    if(!rear&&!distortion&&!fixed&&physical<0)return true;
    if(!hlg::ensureVendorOps())return false;
    auto out=expand(m.get(),16,1024);
    if(!out)return false;
    auto* p=out.get();
    if(rear) {
        const float optical[]={kRatio[0],kRatio[0],kRatio[1],kRatio[1],kRatio[2],kRatio[2]};
        const float zoom[]={kRatio[0],5.f};
        if(!hlg::put(p,kOptical,TYPE_FLOAT,optical,6)||
           !hlg::put(p,ANDROID_CONTROL_ZOOM_RATIO_RANGE,TYPE_FLOAT,zoom,2)||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,{kOptical,ANDROID_CONTROL_ZOOM_RATIO_RANGE})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_SESSION_KEYS,{ANDROID_CONTROL_ZOOM_RATIO,ANDROID_LENS_FOCAL_LENGTH})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,{ANDROID_CONTROL_ZOOM_RATIO})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_RESULT_KEYS,{ANDROID_CONTROL_ZOOM_RATIO}))return false;
        camera_metadata_entry_t b{};
        if(hasByte(m.get(),kModes,2)&&get(m.get(),kBokehFocals,TYPE_FLOAT,2,b)&&
           closeFocal(b.data.f[0],kFocal[1])&&closeFocal(b.data.f[1],kFocal[2])) {
            const float ranges[]={1.f,1.f,kRatio[2],kRatio[2]};
            if(!hlg::put(p,kBokeh,TYPE_FLOAT,ranges,4)||
               !addKeys(p,ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,{kBokeh}))return false;
        }
    }
    if(physical>=0) {
        // The VIII pro modes submit a rear-system ratio even on a fixed physical device.
        const float zoom[]={std::min(1.f,kRatio[physical]),5.f};
        if(!hlg::put(p,ANDROID_CONTROL_ZOOM_RATIO_RANGE,TYPE_FLOAT,zoom,2)||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,{ANDROID_CONTROL_ZOOM_RATIO_RANGE})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,{ANDROID_CONTROL_ZOOM_RATIO})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_RESULT_KEYS,{ANDROID_CONTROL_ZOOM_RATIO}))return false;
    }
    if(fixed) {
        const float range[]={1.f,1.f};
        if(!hlg::put(p,kOptical,TYPE_FLOAT,range,2)||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,{kOptical}))return false;
    }
    if(distortion) {
        const uint8_t modes[]={0,1};
        if(!hlg::put(p,ANDROID_DISTORTION_CORRECTION_AVAILABLE_MODES,TYPE_BYTE,modes,2)||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,{ANDROID_DISTORTION_CORRECTION_AVAILABLE_MODES})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS,{ANDROID_DISTORTION_CORRECTION_MODE})||
           !addKeys(p,ANDROID_REQUEST_AVAILABLE_RESULT_KEYS,{ANDROID_DISTORTION_CORRECTION_MODE}))return false;
    }
    return save(bytes,p);
}
struct Selection {
    int index=-1;
    float ratio=1.f;
    bool active() const { return index>=0; }
    float focal() const { return kFocal[index]; }
};
template<class Bytes>
Selection select(const Bytes& bytes) {
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    camera_metadata_entry_t e{};
    if(!m||!get(m.get(),hlg::kVagueControl,TYPE_BYTE,1,e)||e.data.u8[0]!=1||
       !find_camera_metadata_entry(m.get(),hlg::kSonyFocalLength,&e))return {};
    bool bokeh=false;
    if(!find_camera_metadata_entry(m.get(),kMode,&e)) {
        if(e.type!=TYPE_BYTE||e.count!=1||(e.data.u8[0]!=0&&e.data.u8[0]!=2))return {};
        bokeh=e.data.u8[0]==2;
    }
    Selection s;
    const bool haveRatio=get(m.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,1,e);
    if(haveRatio)s.ratio=e.data.f[0];
    else if(get(m.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,1,e))
        for(int i=0;i<3;++i)if(closeFocal(e.data.f[0],kFocal[i]))s.ratio=kRatio[i];
    if(!std::isfinite(s.ratio)||s.ratio<kRatio[0]-.002f||s.ratio>5.002f)return {};
    s.index=s.ratio>=kRatio[2]-.002f?2:s.ratio>=1.f-.002f?1:0;
    if(bokeh&&s.index==0)return {};
    return s;
}
inline bool erase(camera_metadata_t* m,uint32_t tag) {
    camera_metadata_entry_t e{};
    return find_camera_metadata_entry(m,tag,&e)||!delete_camera_metadata_entry(m,e.index);
}
template<class Bytes>
bool stripSessionZoom(Bytes& bytes) {
    if(!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    return erase(m.get(),ANDROID_CONTROL_ZOOM_RATIO)&&
           erase(m.get(),ANDROID_LENS_FOCAL_LENGTH)&&save(bytes,m.get());
}
template<class Bytes>
bool session(Bytes& bytes,const Selection& s) {
    if(!s.active())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m||!hlg::ensureVendorOps())return false;
    auto out=expand(m.get());
    const float focal=s.focal();
    return out&&hlg::put(out.get(),hlg::kSonyFocalLength,TYPE_FLOAT,&focal,1)&&
        hlg::put(out.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,&focal,1)&&
        erase(out.get(),ANDROID_CONTROL_ZOOM_RATIO)&&save(bytes,out.get());
}
// Sony's capture request/result crops are active-area local, even on sensors
// whose static active-array origin includes the optical-black margins.
inline still::ZoomGeometry localGeometry(still::ZoomGeometry g) {
    g.active[0]=g.active[1]=0;
    return g;
}
template<class Bytes>
bool modernPhysical(const Bytes& bytes) {
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    camera_metadata_entry_t e{},mode{};
    return get(m.get(),hlg::kVagueControl,TYPE_BYTE,1,e)&&e.data.u8[0]==1&&
        get(m.get(),hlg::kUsecase,TYPE_BYTE,1,e)&&e.data.u8[0]==1&&
        get(m.get(),0x80000001,TYPE_INT32,5,e)&&
        (find_camera_metadata_entry(m.get(),kMode,&mode)||
         (mode.type==TYPE_BYTE&&mode.count==1&&mode.data.u8[0]==0));
}
template<class Bytes>
bool cropRequest(Bytes& bytes,float fallbackRatio,float base,float nativeFocal,
                 bool setFocal,const still::ZoomGeometry& publicG,
                 const still::ZoomGeometry& nativeG,still::ZoomTranslation& z) {
    z={};
    if(!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m||!publicG.valid||!nativeG.valid||!hlg::ensureVendorOps())return false;
    camera_metadata_entry_t e{};
    float ratio=fallbackRatio;
    if(get(m.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,1,e))ratio=e.data.f[0];
    if(!std::isfinite(ratio)||ratio<=0||ratio>5.002f)return false;
    // A queued request can carry the previous lens's ratio across reconfiguration.
    // Never request a negative crop or return an invented optical zoom.
    const float relative=std::clamp(ratio/base,1.f,nativeG.maxZoom);
    z.clientCrop=localGeometry(publicG).active;
    if(get(m.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,4,e))
        std::copy_n(e.data.i32,4,z.clientCrop.begin());
    auto c=z.clientCrop;
    const auto a=localGeometry(publicG).active,n=localGeometry(nativeG).active;
    auto inside=[&] {
        return c[2]>0&&c[3]>0&&c[0]>=0&&c[1]>=0&&
            int64_t(c[0])+c[2]<=a[2]&&int64_t(c[1])+c[3]<=a[3];
    };
    if(!inside()) {
        c[0]-=publicG.active[0];c[1]-=publicG.active[1];
        if(!inside())return false;
    }
    const int32_t w=int32_t(double(n[2])*c[2]/a[2]/relative)&~1;
    const int32_t h=int32_t(double(n[3])*c[3]/a[3]/relative)&~1;
    if(w<2||h<2)return false;
    const double cx=(double(c[0])+c[2]/2.0)/a[2];
    const double cy=(double(c[1])+c[3]/2.0)/a[3];
    z.nativeCrop={std::clamp(int32_t(cx*n[2]-w/2.0),0,n[2]-w)&~1,
                  std::clamp(int32_t(cy*n[3]-h/2.0),0,n[3]-h)&~1,w,h};
    z.ratio=base*relative; z.active=true; z.nativeFocal=nativeFocal;
    z.nativeOrigin={nativeG.active[0],nativeG.active[1]};
    auto out=expand(m.get());
    const float neutral=1.f;
    if(!out)return false;
    if(setFocal&&(!hlg::put(out.get(),hlg::kSonyFocalLength,TYPE_FLOAT,&nativeFocal,1)||
                  !hlg::put(out.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,&nativeFocal,1)))return false;
    return hlg::put(out.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,&neutral,1)&&
        hlg::put(out.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,z.nativeCrop.data(),4)&&save(bytes,out.get());
}
template<class Bytes>
bool request(Bytes& bytes,const Selection& selected,const still::ZoomGeometry& publicG,
             const still::ZoomGeometry& nativeG,still::ZoomTranslation& z) {
    return selected.active()&&cropRequest(bytes,selected.ratio,kRatio[selected.index],
                                        selected.focal(),true,publicG,nativeG,z);
}
template<class Bytes>
bool physicalRequest(Bytes& bytes,int index,bool modern,const still::ZoomGeometry& g,
                     still::ZoomTranslation& z) {
    if(index<0||index>=3)return false;
    const float base=modern?kRatio[index]:1.f;
    return cropRequest(bytes,base,base,kFocal[index],false,g,g,z);
}
template<class Bytes>
bool distortion(Bytes& bytes,bool result,bool preferStandard=false) {
    if(!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    camera_metadata_entry_t standard{},vendor{};
    const bool haveS=get(m.get(),ANDROID_DISTORTION_CORRECTION_MODE,TYPE_BYTE,1,standard);
    const bool haveV=get(m.get(),kDistortion,TYPE_BYTE,1,vendor);
    if(result?(!haveV||vendor.data.u8[0]>1):(!haveS||standard.data.u8[0]>1))return true;
    const uint8_t value=result?vendor.data.u8[0]:standard.data.u8[0], off=0;
    auto out=expand(m.get());
    if(!out||!hlg::ensureVendorOps())return false;
    if(result) {
        if(!hlg::put(out.get(),ANDROID_DISTORTION_CORRECTION_MODE,TYPE_BYTE,&value,1))return false;
    } else {
        if((preferStandard||!haveV)&&!hlg::put(out.get(),kDistortion,TYPE_BYTE,&value,1))return false;
        if(!hlg::put(out.get(),ANDROID_DISTORTION_CORRECTION_MODE,TYPE_BYTE,&off,1))return false;
    }
    return save(bytes,out.get());
}
} // namespace pdx217::lens
