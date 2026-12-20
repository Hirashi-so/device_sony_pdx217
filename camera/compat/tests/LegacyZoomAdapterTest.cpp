// SPDX-License-Identifier: Apache-2.0
#include "LegacyZoomAdapter.h"
#include "LensCompat.h"
#include <cassert>
#include <cstdio>
using namespace pdx217;
using Bytes=std::vector<uint8_t>;
static Bytes pack(camera_metadata_t* m) {
    Bytes b(get_camera_metadata_size(m));memcpy(b.data(),m,b.size());return b;
}
int main() {
    assert(hlg::ensureVendorOps());
    const still::ZoomGeometry geometry{{0,0,4032,3024},5.f,2,true};
    for(float focal:{2.67f,6.64f,6.96f}) {
        hlg::Metadata m(allocate_camera_metadata(8,128),free_camera_metadata);
        const float ratio=2;const int32_t full[]={0,0,4032,3024};
        const int32_t af[]={1008,756,3024,2268,1000};
        assert(hlg::put(m.get(),hlg::kSonyFocalLength,TYPE_FLOAT,&focal,1));
        assert(hlg::put(m.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,&ratio,1));
        assert(hlg::put(m.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,full,4));
        assert(hlg::put(m.get(),ANDROID_CONTROL_AF_REGIONS,TYPE_INT32,af,5));
        auto b=pack(m.get());still::ZoomTranslation z;
        assert(legacy::request(b,geometry,z)&&z.legacy&&z.active);
        m=hlg::readMetadata(b.data(),b.size());camera_metadata_entry_t e{};
        assert(find_camera_metadata_entry(m.get(),ANDROID_CONTROL_ZOOM_RATIO,&e));
        assert(!find_camera_metadata_entry(m.get(),hlg::kSonyFocalLength,&e)&&e.data.f[0]==focal);
        assert(!find_camera_metadata_entry(m.get(),ANDROID_SCALER_CROP_REGION,&e));
        assert(std::abs(e.data.i32[2]-2016)<=2&&std::abs(e.data.i32[3]-1512)<=2);
        assert(!find_camera_metadata_entry(m.get(),ANDROID_CONTROL_AF_REGIONS,&e));
        assert(e.data.i32[0]>af[0]&&e.data.i32[2]<af[2]&&e.data.i32[4]==1000);
        assert(legacy::result(b,z));
        m=hlg::readMetadata(b.data(),b.size());
        assert(!find_camera_metadata_entry(m.get(),ANDROID_CONTROL_ZOOM_RATIO,&e));
        assert(std::abs(e.data.f[0]-ratio)<.005f);
        // Never echo the requested ratio if the backend reports an uncropped image.
        hlg::Metadata native(allocate_camera_metadata(2,64),free_camera_metadata);
        assert(hlg::put(native.get(),ANDROID_SCALER_CROP_REGION,TYPE_INT32,full,4));
        b=pack(native.get());assert(legacy::result(b,z));
        m=hlg::readMetadata(b.data(),b.size());
        assert(!find_camera_metadata_entry(m.get(),ANDROID_CONTROL_ZOOM_RATIO,&e)&&e.data.f[0]==1.f);
        b=pack(native.get());auto unchanged=b;
        assert(legacy::request(b,geometry,z)&&!z.active&&b==unchanged);
    }
    hlg::Metadata session(allocate_camera_metadata(8,128),free_camera_metadata);
    const uint8_t one=1,off=0;
    const float focal=6.96f,ratio=2.2f;
    assert(hlg::put(session.get(),hlg::kVagueControl,TYPE_BYTE,&one,1));
    assert(hlg::put(session.get(),ANDROID_CONTROL_ZOOM_RATIO,TYPE_FLOAT,&ratio,1));
    assert(hlg::put(session.get(),ANDROID_LENS_FOCAL_LENGTH,TYPE_FLOAT,&focal,1));
    auto modern=pack(session.get());
    assert(lens::select(modern).index==2);
    assert(hlg::put(session.get(),hlg::kSonyFocalLength,TYPE_FLOAT,&focal,1));
    auto native=pack(session.get());
    assert(!lens::select(native).active());
    assert(lens::stripSessionZoom(native));
    session=hlg::readMetadata(native.data(),native.size());
    camera_metadata_entry_t e{};
    assert(find_camera_metadata_entry(session.get(),ANDROID_CONTROL_ZOOM_RATIO,&e));
    assert(find_camera_metadata_entry(session.get(),ANDROID_LENS_FOCAL_LENGTH,&e));
    assert(!find_camera_metadata_entry(session.get(),hlg::kSonyFocalLength,&e)&&e.data.f[0]==focal);
    session.reset(allocate_camera_metadata(4,64));
    assert(hlg::put(session.get(),lens::kDistortion,TYPE_BYTE,&off,1));
    assert(hlg::put(session.get(),ANDROID_DISTORTION_CORRECTION_MODE,TYPE_BYTE,&one,1));
    native=pack(session.get());modern=native;
    assert(lens::distortion(native,false,false)&&lens::distortion(modern,false,true));
    session=hlg::readMetadata(native.data(),native.size());
    assert(!find_camera_metadata_entry(session.get(),lens::kDistortion,&e)&&e.data.u8[0]==off);
    session=hlg::readMetadata(modern.data(),modern.size());
    assert(!find_camera_metadata_entry(session.get(),lens::kDistortion,&e)&&e.data.u8[0]==one);
    puts("PASS: native focal and distortion preserved; zoom, crop and metering mapped; actual result used; modern route isolated");
}
