#pragma once

#include "JpegRMetadata.h"
#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <aidl/android/hardware/camera/device/CameraBlobId.h>
#include <aidl/android/hardware/camera/device/CaptureResult.h>
#include <aidl/android/hardware/camera/device/BufferCache.h>
#include <android/hardware/graphics/allocator/4.0/IAllocator.h>
#include <android/hardware/graphics/mapper/4.0/IMapper.h>
#include <android/hardware_buffer.h>
#include <vndk/hardware_buffer.h>
#include <cutils/native_handle.h>
#include <ultrahdr/jpegdecoderhelper.h>
#include <ultrahdr/jpegencoderhelper.h>
#include <ultrahdr_api.h>
#include <sys/stat.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <map>
#include <mutex>
#include <optional>

namespace pdx217::jpegr {
namespace gm=android::hardware::graphics::mapper::V4_0;
namespace ga=android::hardware::graphics::allocator::V4_0;
using B=hd::V3_2::StreamBuffer;
using ABuffer=std::shared_ptr<AHardwareBuffer>;
using android::hardware::hidl_handle;
using android::hardware::hidl_vec;

inline bool fenceReady(const hidl_handle& fence) {
    auto* f=fence.getNativeHandle();
    if(!f||(!f->numFds&&!f->numInts))return true;
    if(f->numFds!=1||f->numInts||f->data[0]<0)return false;
    pollfd p{f->data[0],POLLIN,0};
    int rc;
    do {rc=poll(&p,1,3000);}while(rc<0&&errno==EINTR);
    return rc==1&&(p.revents&POLLIN)&&!(p.revents&(POLLERR|POLLHUP|POLLNVAL));
}

inline ABuffer importBuffer(const native_handle_t* h,int fmt,int w,int height,
                            uint64_t usage,uint32_t stride) {
    if(!h||h->numFds!=2||h->numInts<23||h->data[0]<0)return {};
    const int* f=h->data+h->numFds;
    if(uint32_t(f[0])!=0x676d736d||f[6]!=fmt||f[4]!=w||f[5]!=height||
       f[13]<=0||stride<uint32_t(w))return {};
    const uint64_t actual=uint32_t(f[11])|(uint64_t(uint32_t(f[12]))<<32);
    if((actual&0x4000)||(actual&usage)!=usage)return {};
    const uint64_t need=uint64_t(stride)*height*(fmt==kRaw?2:1);
    struct stat st{};
    if(need>uint32_t(f[13])||fstat(h->data[0],&st)!=0||
       (st.st_size>0&&uint64_t(st.st_size)<need))return {};
    AHardwareBuffer_Desc d{};
    d.width=w;d.height=height;d.layers=1;d.format=fmt;d.usage=actual;d.stride=stride;
    AHardwareBuffer* ptr=nullptr;
    if(AHardwareBuffer_createFromHandle(&d,h,AHARDWAREBUFFER_CREATE_FROM_HANDLE_METHOD_CLONE,&ptr)||!ptr)
        return {};
    return ABuffer(ptr,AHardwareBuffer_release);
}

struct Source {
    ABuffer buffer;
    hidl_handle native;
    uint32_t stride=0;
};
inline Source allocateRaw(uint64_t usage) {
    auto mapper=gm::IMapper::getService();
    auto alloc=ga::IAllocator::getService();
    if(!mapper||!alloc)return {};
    gm::IMapper::BufferDescriptorInfo info{};
    info.name="Pdx217JpegRRaw";info.width=kRawWidth;info.height=kRawHeight;
    info.layerCount=1;info.format=static_cast<decltype(info.format)>(kRaw);
    info.usage=usage|kRead;info.reservedSize=0;
    gm::BufferDescriptor descriptor;
    bool ok=false;
    auto mr=mapper->createDescriptor(info,[&](gm::Error e,const auto& d){
        if(e==gm::Error::NONE){descriptor=d;ok=true;}
    });
    if(!mr.isOk()||!ok)return {};
    Source source;
    auto ar=alloc->allocate(descriptor,1,[&](gm::Error e,uint32_t stride,const auto& handles){
        if(e!=gm::Error::NONE||handles.size()!=1)return;
        source.buffer=importBuffer(handles[0].getNativeHandle(),kRaw,kRawWidth,kRawHeight,kRead,stride);
        if(source.buffer) {
            auto* clone=native_handle_clone(handles[0].getNativeHandle());
            if(!clone){source.buffer.reset();return;}
            source.native.setTo(clone,true);
        }
        source.stride=stride;
    });
    if(!ar.isOk())return {};
    return source;
}

class Mapping {
public:
    Mapping(AHardwareBuffer* b,uint64_t usage):mBuffer(b) {
        if(b&&AHardwareBuffer_lock(b,usage,-1,nullptr,&data)==0)mLocked=true;
        else data=nullptr;
    }
    ~Mapping(){if(mLocked)AHardwareBuffer_unlock(mBuffer,nullptr);}
    bool unlock() {
        if(!mLocked)return false;
        mLocked=false;
        return AHardwareBuffer_unlock(mBuffer,nullptr)==0;
    }
    void* data=nullptr;
private:
    AHardwareBuffer* mBuffer;
    bool mLocked=false;
};

struct FrameInfo {
    Calibration cal{};
    std::array<float,3> neutral{};
    std::array<float,4> gains{};
    std::array<int32_t,4> crop{0,0,kRawWidth,kRawHeight};
    float focal=0,zoom=1;
    float reportedFocal=0,reportedSonyFocal=0;
    std::string activeId;
    bool resultCrop=false;
    bool metadataDone=false,failed=false,requestError=false;
    int orientation=0;
    bool jpegDone=false,rawDone=false,good=true;
    bool jpegFenceReady=false,firstJpeg=false;
    uint32_t frame=0;
    uint64_t clientId=0,rawId=0;
    bool publicRaw=false, injectedRaw=false;
    Source publicSource{};
    ad::StreamBuffer rawResult;
    ABuffer target;
    ad::StreamBuffer jpegResult;
};

inline void update(FrameInfo& f,const ad::CameraMetadata& bytes,int partial) {
    auto m=hlg::readMetadata(bytes.metadata.data(),bytes.metadata.size());
    camera_metadata_entry_t e{};
    if(m) {
        if(entry(m.get(),ANDROID_SENSOR_NEUTRAL_COLOR_POINT,TYPE_RATIONAL,3,e))
            for(int i=0;i<3;++i)f.neutral[i]=rat(e.data.r[i]);
        if(entry(m.get(),ANDROID_COLOR_CORRECTION_GAINS,TYPE_FLOAT,4,e))
            std::copy_n(e.data.f,4,f.gains.begin());
        if(entry(m.get(),ANDROID_SENSOR_DYNAMIC_BLACK_LEVEL,TYPE_FLOAT,4,e))
            std::copy_n(e.data.f,4,f.cal.sensor.black.begin());
        if(entry(m.get(),ANDROID_SENSOR_DYNAMIC_WHITE_LEVEL,TYPE_INT32,1,e))
            f.cal.sensor.white=e.data.i32[0];
        if(entry(m.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,4,e)) {
            std::copy_n(e.data.i32,4,f.crop.begin());
            f.resultCrop=true;
        }
        if(!find_camera_metadata_entry(m.get(),ANDROID_LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID,&e)&&
           e.type==TYPE_BYTE&&e.count>=2&&e.count<=32&&e.data.u8[e.count-1]==0)
            f.activeId.assign(reinterpret_cast<const char*>(e.data.u8),e.count-1);
        if(entry(m.get(),hlg::kSonyFocalLength,TYPE_FLOAT,1,e))
            f.reportedSonyFocal=e.data.f[0];
        if(entry(m.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,1,e))f.zoom=e.data.f[0];
        if(entry(m.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,1,e)) {
            f.focal=e.data.f[0];f.reportedFocal=e.data.f[0];
        }
        if(entry(m.get(),ANDROID_JPEG_ORIENTATION,TYPE_INT32,1,e))f.orientation=e.data.i32[0];
    }
    if(partial>=f.cal.partials)f.metadataDone=true;
}

inline bool prepareLuma(FrameInfo& f,const Source& raw,Plane& plane) {
    const float reported=f.reportedSonyFocal>0?f.reportedSonyFocal:
                         f.reportedFocal>0?f.reportedFocal:f.focal;
    if(f.cal.requireResultIdentity&&
       (f.activeId.empty()||f.activeId!=f.cal.physicalId||!f.resultCrop||
        (f.reportedFocal<=0&&f.reportedSonyFocal<=0)))return false;
    if(!matchesSensor(f.cal,f.activeId,reported)||
       (f.reportedFocal>0&&!sameFocal(f.cal.focal,f.reportedFocal))||
       !std::isfinite(f.zoom)||f.zoom<.99f||f.zoom>f.cal.maxZoom+.01f)return false;
    auto crop=f.crop;
    if(!localCrop(f.cal,crop))return false;
    const auto& n=f.neutral;
    const auto& g=f.gains;
    std::array<float,3> wb{};
    if(n[0]>0&&n[1]>0&&n[2]>0)wb={n[1]/n[0],1,n[1]/n[2]};
    else if(g[0]>0&&g[1]>0&&g[2]>0&&g[3]>0) {
        float green=(g[1]+g[2])*.5f;
        wb={g[0]/green,1,g[3]/green};
    } else return false;
    for(int i=0;i<3;++i)f.cal.sensor.luma[i]=wb[i]*f.cal.forward[i];
    f.cal.sensor.stride=raw.stride;
    Mapping map(raw.buffer.get(),kRead);
    if(!map.data||!rawLuma(static_cast<const uint16_t*>(map.data),
        size_t(raw.stride)*kRawHeight,f.cal.sensor,plane)||!map.unlock())return false;
    return cropForCapture(plane,kRawWidth,kRawHeight,crop,f.zoom);
}

inline bool decodeSdr(const uint8_t* jpeg,size_t size,const Route& route,Plane& sdr) {
    ultrahdr::JpegDecoderHelper decoder;
    if(decoder.parseImage(jpeg,size).error_code!=UHDR_CODEC_OK||
       decoder.getDecompressedImageWidth()!=unsigned(route.width)||
       decoder.getDecompressedImageHeight()!=unsigned(route.height))return false;
    if(decoder.decompressImage(jpeg,size,ultrahdr::DECODE_TO_RGB_CS).error_code!=UHDR_CODEC_OK)
        return false;
    auto img=decoder.getDecompressedImage();
    int channels=img.fmt==UHDR_IMG_FMT_32bppRGBA8888?4:
                 img.fmt==UHDR_IMG_FMT_24bppRGB888?3:0;
    if(!channels||img.stride[0]<img.w||!img.planes[0]||img.w%4||img.h%4)return false;
    std::array<float,256> lut{};
    for(int i=0;i<256;++i) {
        float v=i/255.f;lut[i]=v<=.04045f?v/12.92f:std::pow((v+.055f)/1.055f,2.4f);
    }
    sdr={int(img.w)/4,int(img.h)/4,std::vector<float>(size_t(img.w/4)*(img.h/4))};
    const auto* p=static_cast<const uint8_t*>(img.planes[0]);
    for(unsigned y=0;y<img.h;y+=4)for(unsigned x=0;x<img.w;x+=4) {
        float luma=0;
        for(unsigned dy=0;dy<4;++dy)for(unsigned dx=0;dx<4;++dx) {
            const auto* v=p+(size_t(y+dy)*img.stride[0]+x+dx)*channels;
            luma+=.2126f*lut[v[0]]+.7152f*lut[v[1]]+.0722f*lut[v[2]];
        }
        sdr.data[size_t(y/4)*sdr.width+x/4]=luma/16;
    }
    return true;
}

inline bool encodeGainMap(const uint8_t* jpeg,size_t bytes,const GainMap& map,
                          uint8_t* output,size_t capacity,size_t& written) {
    ultrahdr::JpegEncoderHelper gainEncoder;
    const uint8_t* planes[]={map.data.data(),nullptr,nullptr};
    const unsigned strides[]={unsigned(map.width),0,0};
    if(gainEncoder.compressImage(planes,strides,map.width,map.height,
            UHDR_IMG_FMT_8bppYCbCr400,93,nullptr,0).error_code!=UHDR_CODEC_OK)return false;
    auto gain=gainEncoder.getCompressedImage();
    uhdr_compressed_image_t base{};
    base.data=const_cast<uint8_t*>(jpeg);base.data_sz=base.capacity=bytes;
    base.cg=UHDR_CG_BT_709;base.ct=UHDR_CT_SRGB;base.range=UHDR_CR_FULL_RANGE;
    uhdr_gainmap_metadata_t meta{};
    for(int i=0;i<3;++i) {
        meta.min_content_boost[i]=1;
        meta.max_content_boost[i]=std::exp2(map.maxEv);
        meta.gamma[i]=1;
        meta.offset_sdr[i]=meta.offset_hdr[i]=1.f/64;
    }
    meta.hdr_capacity_min=1;
    meta.hdr_capacity_max=std::max(1.01f,std::exp2(map.maxEv));
    meta.use_base_cg=true;
    std::unique_ptr<uhdr_codec_private_t,decltype(&uhdr_release_encoder)> enc(
        uhdr_create_encoder(),uhdr_release_encoder);
    if(!enc||uhdr_enc_set_compressed_image(enc.get(),&base,UHDR_BASE_IMG).error_code!=UHDR_CODEC_OK||
       uhdr_enc_set_gainmap_image(enc.get(),&gain,&meta).error_code!=UHDR_CODEC_OK||
       uhdr_encode(enc.get()).error_code!=UHDR_CODEC_OK)return false;
    auto* result=uhdr_get_encoded_stream(enc.get());
    if(!result||!result->data||result->data_sz>capacity||result->data_sz<4)return false;
    memcpy(output,result->data,result->data_sz);written=result->data_sz;
    return true;
}

inline bool convert(FrameInfo& f,const Source& raw,const Route& route) {
    struct NativeBlob {uint16_t id,pad;uint32_t size;};
    static_assert(sizeof(NativeBlob)==8);
    using Blob=ad::CameraBlob;
    Plane linear,sdr;
    if(!prepareLuma(f,raw,linear))return false;
    Mapping target(f.target.get(),kRead|kWrite);
    if(!target.data||route.capacity<int(sizeof(NativeBlob)+sizeof(Blob)))return false;
    auto* data=static_cast<uint8_t*>(target.data);
    NativeBlob footer{};
    memcpy(&footer,data+route.capacity-sizeof(footer),sizeof(footer));
    if(footer.id!=0xff||footer.size<4||footer.size>size_t(route.capacity)-sizeof(footer)||
       data[0]!=0xff||data[1]!=0xd8||
       !decodeSdr(data,footer.size,route,sdr))return false;
    GainMap map;
    if(!generate(linear,sdr,map)) {
        // A uniformly dark exposure needs no highlight boost, but mismatched highlights must fail.
        if(*std::max_element(sdr.data.begin(),sdr.data.end())>.25f)return false;
        map.width=sdr.width;map.height=sdr.height;
        map.data.assign(sdr.data.size(),0);
    }
    size_t written=0;
    if(!encodeGainMap(data,footer.size,map,data,route.capacity-sizeof(Blob),written))return false;
    Blob header{};
    header.blobId=ad::CameraBlobId::JPEG;header.blobSizeBytes=static_cast<int32_t>(written);
    memcpy(data+route.capacity-sizeof(header),&header,sizeof(header));
    if(!target.unlock())return false;
    ALOGI("JPEG_R frame=%u size=%zu gainEV=%.3f correlation=%.3f",f.frame,written,map.maxEv,map.correlation);
    return true;
}

class Bridge {
public:
    bool selected(int32_t id) {
        std::lock_guard lock(mLock);return mRoute.active()&&(id==mRoute.jpeg||id==mRoute.raw);
    }
    bool active() {std::lock_guard lock(mLock);return mRoute.active();}
    bool idle() {std::lock_guard lock(mLock);return !mPending&&!mPoisoned;}
    void hiddenFlush(std::vector<int32_t>& ids) {
        std::lock_guard lock(mLock);
        if(mRoute.active()&&(!mRoute.sharedRaw||(mPending&&mPending->injectedRaw))&&
           std::find(ids.begin(),ids.end(),mRoute.jpeg)!=ids.end()&&
           std::find(ids.begin(),ids.end(),mRoute.raw)==ids.end())ids.push_back(mRoute.raw);
    }
    bool configure(const Route& route,const Calibration& cal,std::vector<ad::HalStream>& out) {
        std::lock_guard lock(mLock);
        if(mPending||mPoisoned)return false;
        if(!route.active()){clear();return true;}
        auto j=std::find_if(out.begin(),out.end(),[&](auto& s){return s.id==route.jpeg;});
        auto r=std::find_if(out.begin(),out.end(),[&](auto& s){return s.id==route.raw;});
        if(j==out.end()||r==out.end()||int(j->overrideFormat)!=kBlob||int(r->overrideFormat)!=kRaw||
           !cal.valid||j->maxBuffers<1||r->maxBuffers<1||
           ((uint64_t(j->producerUsage)|uint64_t(r->producerUsage))&0x4000))return false;
        auto raw=allocateRaw(uint64_t(r->producerUsage));
        if(!raw.buffer)return false;
        if(mRoute.raw!=route.raw||mRoute.sharedRaw!=route.sharedRaw)mRawTargets.clear();
        if(mRoute.jpeg!=route.jpeg||mRoute.capacity!=route.capacity||
           mRoute.width!=route.width||mRoute.height!=route.height)mTargets.clear();
        if(route.sharedRaw) {
            if(mPrivateRawId<=kPrivateRawFloor)return false;
            --mPrivateRawId;
        }
        mRoute=route;mCal=cal;mRaw=std::move(raw);mSent=false;
        j->overrideDataSpace=decltype(j->overrideDataSpace)::JPEG_R;
        j->producerUsage=static_cast<decltype(j->producerUsage)>(uint64_t(j->producerUsage)|kRead|kWrite);
        j->maxBuffers=1;
        if(route.sharedRaw) {
            r->producerUsage=static_cast<decltype(r->producerUsage)>(uint64_t(r->producerUsage)|kRead);
        } else out.erase(r);
        ALOGI("JPEG_R route active: JPEG=%d RAW=%d %dx%d capacity=%d stride=%u",
              route.jpeg,route.raw,route.width,route.height,route.capacity,mRaw.stride);
        ALOGI("JPEG_R RAW source: %s",route.sharedRaw?"shared public stream":"private stream");
        return true;
    }
    void forget(const std::vector<ad::BufferCache>& caches) {
        std::lock_guard lock(mLock);
        for(const auto& c:caches) {
            if(c.streamId==mRoute.jpeg)mTargets.erase(uint64_t(c.bufferId));
            if(mRoute.sharedRaw&&c.streamId==mRoute.raw)mRawTargets.erase(uint64_t(c.bufferId));
        }
    }
    bool prepare(hd::V3_4::CaptureRequest& request) {
        std::lock_guard lock(mLock);
        if(!mRoute.active())return true;
        auto& b=request.v3_2;
        size_t index=b.outputBuffers.size(), rawIndex=b.outputBuffers.size();
        for(size_t i=0;i<b.outputBuffers.size();++i) {
            if(b.outputBuffers[i].streamId>=kHiddenStart)return false;
            if(mRoute.sharedRaw&&b.outputBuffers[i].streamId==mRoute.raw) {
                if(rawIndex!=b.outputBuffers.size())return false;
                rawIndex=i;
                const auto& rb=b.outputBuffers[i];
                if(!rb.bufferId||rb.bufferId>=kPrivateRawFloor)return false;
                if(auto* h=rb.buffer.getNativeHandle()) {
                    if(h->numFds!=2||h->numInts<23)return false;
                    const uint32_t stride=uint32_t(h->data[h->numFds+2]);
                    auto buffer=importBuffer(h,kRaw,kRawWidth,kRawHeight,kRead,stride);
                    if(!buffer)return false;
                    if(!mRawTargets.count(rb.bufferId)&&mRawTargets.size()>=128)return false;
                    mRawTargets[rb.bufferId]={std::move(buffer),stride};
                }
                if(!mRawTargets.count(rb.bufferId))return false;
            }
            if(b.outputBuffers[i].streamId==mRoute.jpeg) {
                if(index!=b.outputBuffers.size())return false;
                index=i;
            }
        }
        if(index==b.outputBuffers.size())return true;
        if(mPending||mPoisoned||b.inputBuffer.streamId!=-1||request.physicalCameraSettings.size()!=0)return false;
        auto& j=b.outputBuffers[index];
        if(!j.bufferId||!fenceReady(j.acquireFence))return false;
        auto it=mTargets.find(j.bufferId);
        if(auto* h=j.buffer.getNativeHandle()) {
            auto target=importBuffer(h,kBlob,mRoute.capacity,1,kRead|kWrite,mRoute.capacity);
            if(!target||it!=mTargets.end()||mTargets.size()>=32)return false;
            Target cached;
            cached.buffer=std::move(target);
            auto* clone=native_handle_clone(h);
            if(!clone)return false;
            cached.native.setTo(clone,true);
            it=mTargets.emplace(j.bufferId,std::move(cached)).first;
        }
        if(it==mTargets.end())return false;
        FrameInfo f;
        f.cal=mCal;f.crop=mCal.active;f.frame=b.frameNumber;f.clientId=j.bufferId;f.target=it->second.buffer;
        auto settings=hlg::readMetadata(b.settings.data(),b.settings.size());
        camera_metadata_entry_t e{};
        if(settings) {
            if(entry(settings.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,1,e))f.focal=e.data.f[0];
            if(entry(settings.get(),ANDROID_JPEG_ORIENTATION,TYPE_INT32,1,e))f.orientation=e.data.i32[0];
            if(entry(settings.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,4,e))
                std::copy_n(e.data.i32,4,f.crop.begin());
            if(entry(settings.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,1,e))f.zoom=e.data.f[0];
        }
        f.firstJpeg=!it->second.sent;
        if(f.firstJpeg) {
            auto* clone=native_handle_clone(it->second.native.getNativeHandle());
            if(!clone)return false;
            j.buffer.setTo(clone,true);
        } else j.buffer.setTo(nullptr,false);
        j.acquireFence.setTo(nullptr,false);
        if(rawIndex!=b.outputBuffers.size()) {
            const auto& raw=b.outputBuffers[rawIndex];
            const auto& cached=mRawTargets.at(raw.bufferId);
            f.publicRaw=true;f.rawId=raw.bufferId;
            f.publicSource.buffer=cached.buffer;f.publicSource.stride=cached.stride;
        } else {
            b.outputBuffers.resize(b.outputBuffers.size()+1);
            auto& raw=b.outputBuffers[b.outputBuffers.size()-1];
            raw={};raw.streamId=mRoute.raw;raw.bufferId=mRoute.sharedRaw?mPrivateRawId:1;
            raw.status=hd::V3_2::BufferStatus::OK;
            f.rawId=raw.bufferId;f.injectedRaw=true;
            if(!mSent) {
                auto* handle=native_handle_clone(mRaw.native.getNativeHandle());
                if(!handle)return false;
                raw.buffer.setTo(handle,true);
            }
        }
        it->second.sent=true;
        mFirst=f.injectedRaw&&!mSent;
        if(f.injectedRaw)mSent=true;
        mPending=std::move(f);
        return true;
    }
    void cancel(uint32_t frame,bool uncertain=false) {
        std::lock_guard lock(mLock);
        if(!mPending||mPending->frame!=frame)return;
        if(uncertain){mPoisoned=true;return;}
        if(mFirst)mSent=false;
        auto it=mTargets.find(mPending->clientId);
        if(it!=mTargets.end()&&mPending->firstJpeg)it->second.sent=false;
        mPending.reset();
    }
    bool finish(const hd::V3_2::CaptureResult& in,ad::CaptureResult& out,bool& error) {
        std::lock_guard lock(mLock);
        error=false;
        if(!mRoute.active())return true;
        auto it=out.outputBuffers.begin();
        for(const auto& b:in.outputBuffers) {
            if(b.streamId!=mRoute.jpeg&&b.streamId!=mRoute.raw){++it;continue;}
            if(!mPending||mPending->frame!=in.frameNumber) {
                if(mRoute.sharedRaw&&b.streamId==mRoute.raw&&b.bufferId<kPrivateRawFloor) {
                    ++it;continue;
                }
                return false;
            }
            auto& f=*mPending;
            const bool ready=fenceReady(b.releaseFence);
            const bool good=ready&&b.status==hd::V3_2::BufferStatus::OK;
            f.good&=good;
            if(!ready)mPoisoned=true;
            if(b.streamId==mRoute.jpeg) {
                if(f.jpegDone||(b.bufferId&&b.bufferId!=f.clientId))return false;
                f.jpegDone=true;f.jpegFenceReady=ready;f.jpegResult=std::move(*it);
            } else {
                if(f.rawDone||(b.bufferId&&b.bufferId!=f.rawId))return false;
                f.rawDone=true;
                if(f.publicRaw) {
                    f.rawResult=std::move(*it);
                    if(ready)f.rawResult.releaseFence={};
                }
            }
            it=out.outputBuffers.erase(it);
        }
        if(mPending&&mPending->frame==in.frameNumber) {
            update(*mPending,out.result,out.partialResult);
            complete(out,error);
        }
        return true;
    }
    bool notifyError(uint32_t frame,int32_t stream,hd::V3_2::ErrorCode code,
                     bool& suppress,ad::CaptureResult& result,bool& error) {
        std::lock_guard lock(mLock);
        suppress=false;error=false;
        if(!mPending||mPending->frame!=frame) {
            suppress=mRoute.active()&&!mRoute.sharedRaw&&stream==mRoute.raw;
            return false;
        }
        auto& f=*mPending;
        if(code==hd::V3_2::ErrorCode::ERROR_BUFFER&&(stream==mRoute.raw||stream==mRoute.jpeg)) {
            f.failed=true;suppress=stream==mRoute.jpeg||!f.publicRaw;
        } else if(code==hd::V3_2::ErrorCode::ERROR_REQUEST||code==hd::V3_2::ErrorCode::ERROR_RESULT) {
            f.failed=true;f.metadataDone=true;
            f.requestError=code==hd::V3_2::ErrorCode::ERROR_REQUEST;
        }
        result.frameNumber=frame;result.inputBuffer.streamId=-1;
        complete(result,error);
        return !result.outputBuffers.empty();
    }
private:
    void complete(ad::CaptureResult& out,bool& error) {
        if(!mPending||!mPending->jpegDone||!mPending->rawDone||
           (!mPending->metadataDone&&!mPending->failed&&!mPoisoned))return;
        auto& f=*mPending;
        const bool good=f.good&&!f.failed&&!mPoisoned&&convert(f,f.publicRaw?f.publicSource:mRaw,mRoute);
        auto& j=f.jpegResult;
        j.buffer={};j.acquireFence={};j.bufferId=static_cast<int64_t>(f.clientId);
        if(f.jpegFenceReady)j.releaseFence={};
        if(!good) {
            j.status=ad::BufferStatus::ERROR;
            error=!f.requestError;
            ALOGE("JPEG_R frame=%u conversion failed metadata=%d good=%d focal=%g zoom=%g crop=%d,%d,%d,%d",
                  f.frame,int(f.metadataDone),int(f.good),f.focal,f.zoom,
                  f.crop[0],f.crop[1],f.crop[2],f.crop[3]);
        }
        if(f.publicRaw) {
            f.rawResult.buffer={};f.rawResult.acquireFence={};
            f.rawResult.bufferId=static_cast<int64_t>(f.rawId);
            out.outputBuffers.push_back(std::move(f.rawResult));
        }
        out.outputBuffers.push_back(std::move(j));
        mPending.reset();
    }
    void clear() {mRoute={};mRaw={};mTargets.clear();mRawTargets.clear();mSent=false;}
    static constexpr uint64_t kPrivateRawFloor=INT64_MAX-65536;
    uint64_t mPrivateRawId=INT64_MAX;
    struct RawTarget {ABuffer buffer;uint32_t stride;};
    std::map<uint64_t,RawTarget> mRawTargets;
    std::mutex mLock;
    Route mRoute{};
    Calibration mCal{};
    Source mRaw{};
    struct Target {ABuffer buffer;hidl_handle native;bool sent=false;};
    std::map<uint64_t,Target> mTargets;
    std::optional<FrameInfo> mPending;
    bool mSent=false,mFirst=false,mPoisoned=false;
};
} // namespace pdx217::jpegr
