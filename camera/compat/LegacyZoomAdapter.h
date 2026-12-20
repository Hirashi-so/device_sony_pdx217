/*
 * Copyright (C) 2019 The Android Open Source Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Coordinate transforms adapted from frameworks/av/services/camera/
 * libcameraservice/device3/ZoomRatioMapper.cpp.
 */
#pragma once

#include "SonyStillSession.h"

namespace pdx217::legacy {

inline void scalePoint(int32_t* p, float scale, int32_t w, int32_t h, bool clamp) {
    const int32_t limits[] = {w,h};
    for (size_t i=0;i<2;++i) {
        const int32_t center=(limits[i]-2)/2;
        p[i]=int32_t(std::round((double(p[i])-center)*scale+center));
        if(clamp)p[i]=std::clamp(p[i],0,limits[i]-1);
    }
}

inline void scaleGeometry(camera_metadata_t* m, float scale, int32_t w, int32_t h, bool result) {
    camera_metadata_entry_t e{};
    for(uint32_t tag:{ANDROID_CONTROL_AF_REGIONS,ANDROID_CONTROL_AE_REGIONS,ANDROID_CONTROL_AWB_REGIONS}) {
        if(find_camera_metadata_entry(m,tag,&e)||e.type!=TYPE_INT32||e.count%5)continue;
        for(size_t i=0;i<e.count;i+=5) {
            auto* p=e.data.i32+i;
            if(!p[4])continue;
            scalePoint(p,scale,w,h,true);
            int32_t end[]={p[2]-1,p[3]-1};
            scalePoint(end,scale,w,h,true);
            p[2]=std::max(p[0],end[0]+1);
            p[3]=std::max(p[1],end[1]+1);
        }
    }
    if(!find_camera_metadata_entry(m,ANDROID_SCALER_CROP_REGION,&e)&&e.type==TYPE_INT32&&e.count==4) {
        auto* p=e.data.i32;
        int32_t end[]={p[0]+p[2]-1,p[1]+p[3]-1};
        scalePoint(p,scale,w,h,true);
        scalePoint(end,scale,w,h,true);
        p[2]=end[0]-p[0]+1;
        p[3]=end[1]-p[1]+1;
    }
    if(result)for(uint32_t tag:{ANDROID_STATISTICS_FACE_RECTANGLES,ANDROID_STATISTICS_FACE_LANDMARKS}) {
        if(find_camera_metadata_entry(m,tag,&e)||e.type!=TYPE_INT32||e.count%2)continue;
        for(size_t i=0;i<e.count;i+=2)scalePoint(e.data.i32+i,scale,w,h,false);
    }
}

inline float actualRatio(camera_metadata_t* m,int32_t w,int32_t h) {
    camera_metadata_entry_t e{};
    if(find_camera_metadata_entry(m,ANDROID_SCALER_CROP_REGION,&e)||e.type!=TYPE_INT32||e.count!=4)return 1;
    const auto* p=e.data.i32;
    const float cx=w/2.f,cy=h/2.f;
    if(p[2]<=0||p[3]<=0)return 1;
    const float d[]={cx-p[0],cy-p[1],p[0]+p[2]-cx,p[1]+p[3]-cy};
    const float half[]={cx,cy,cx,cy};
    float ratio=INFINITY;
    for(size_t i=0;i<4;++i) {
        if(d[i]<=0)return 1;
        ratio=std::min(ratio,std::max(1.f,half[i]/d[i]));
    }
    return ratio;
}

template<class Bytes>
bool request(Bytes& bytes,const still::ZoomGeometry& g,still::ZoomTranslation& z) {
    z={};
    if(!g.valid||!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    camera_metadata_entry_t e{};
    if(find_camera_metadata_entry(m.get(),ANDROID_CONTROL_ZOOM_RATIO,&e))return true;
    if(e.type!=TYPE_FLOAT||e.count!=1||!std::isfinite(e.data.f[0])||e.data.f[0]<=0)return false;
    const float ratio=std::clamp(e.data.f[0],1.f,g.maxZoom);
    if(ratio!=1)scaleGeometry(m.get(),1.f/ratio,g.active[2],g.active[3],false);
    // The native HIDL HAL consumes crop coordinates, not CONTROL_ZOOM_RATIO.
    if(delete_camera_metadata_entry(m.get(),e.index))return false;
    z.active=true;z.legacy=true;z.ratio=ratio;z.clientCrop=g.active;
    bytes.resize(get_camera_metadata_size(m.get()));
    memcpy(bytes.data(),m.get(),bytes.size());
    return true;
}

template<class Bytes>
bool result(Bytes& bytes,const still::ZoomTranslation& z) {
    if(!z.legacy||!bytes.size())return true;
    auto m=hlg::readMetadata(bytes.data(),bytes.size());
    if(!m)return false;
    camera_metadata_entry_t crop{};
    // Match the framework's partial-result behavior using only the actual HAL crop.
    if(find_camera_metadata_entry(m.get(),ANDROID_SCALER_CROP_REGION,&crop))return true;
    const int32_t w=z.clientCrop[2],h=z.clientCrop[3];
    const float ratio=actualRatio(m.get(),w,h);
    if(ratio!=1)scaleGeometry(m.get(),ratio,w,h,true);
    hlg::Metadata out(allocate_camera_metadata(get_camera_metadata_entry_count(m.get())+1,
                     get_camera_metadata_data_count(m.get())+16),free_camera_metadata);
    if(!out||append_camera_metadata(out.get(),m.get())||
       !hlg::put(out.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,&ratio,1)||
       sort_camera_metadata(out.get()))return false;
    bytes.resize(get_camera_metadata_size(out.get()));
    memcpy(bytes.data(),out.get(),bytes.size());
    return true;
}

} // namespace pdx217::legacy
