#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace pdx217::jpegr {

struct Plane {
    int width = 0, height = 0;
    std::vector<float> data;
    float at(int x, int y) const { return data[size_t(y)*width+x]; }
    bool valid() const {
        return width>=8 && height>=8 && width<=8192 && height<=8192 &&
               data.size()==size_t(width)*height;
    }
    float sample(float x, float y) const {
        x=std::clamp(x,0.f,float(width-1));
        y=std::clamp(y,0.f,float(height-1));
        const int i=int(x), j=int(y);
        const int u=std::min(i+1,width-1), v=std::min(j+1,height-1);
        const float a=x-i,b=y-j;
        return (1-b)*((1-a)*at(i,j)+a*at(u,j))+
               b*((1-a)*at(i,v)+a*at(u,v));
    }
};

struct Sensor {
    int width = 0, height = 0, stride = 0;
    std::array<float,4> black{};
    float white = 0;
    // Convert unbalanced linear sensor RGB to linear output luminance.
    std::array<float,3> luma{};
    // Map row-major CFA positions to RGB channels.
    std::array<uint8_t,4> channels{0,1,1,2};
};

inline bool rawLuma(const uint16_t* pixels, size_t count, const Sensor& sensor, Plane& out) {
    const int w=sensor.width,h=sensor.height;
    if (!pixels || w<32 || h<32 || w>8192 || h>8192 || (w&3) || (h&3) ||
        sensor.stride<w || sensor.stride>16384 || count<size_t(h-1)*sensor.stride+w ||
        !std::isfinite(sensor.white) ||
        sensor.white<=0 || sensor.white>65535) return false;
    for (auto x:sensor.black)
        if (!std::isfinite(x) || x<0 || x>=sensor.white) return false;
    for (auto x:sensor.luma)
        if (!std::isfinite(x) || std::abs(x)>8) return false;
    std::array<int,3> counts{};
    for(auto channel:sensor.channels) {
        if(channel>=counts.size())return false;
        ++counts[channel];
    }
    if(counts!=std::array<int,3>{1,2,1})return false;
    out={w/4,h/4,std::vector<float>(size_t(w/4)*(h/4))};
    for (int y=0;y<h;y+=4) for (int x=0;x<w;x+=4) {
        float c[4]{};
        for (int dy=0;dy<4;++dy) for (int dx=0;dx<4;++dx) {
            int k=(dy&1)*2+(dx&1);
            c[k]+=std::clamp((pixels[size_t(y+dy)*sensor.stride+x+dx]-sensor.black[k])/
                            (sensor.white-sensor.black[k]),0.f,1.f);
        }
        float v=0;
        for(int k=0;k<4;++k) {
            const auto channel=sensor.channels[k];
            v+=c[k]*sensor.luma[channel]/counts[channel];
        }
        v*=.25f;
        out.data[size_t(y/4)*out.width+x/4]=std::max(0.f,v);
    }
    return true;
}


// Use the native crop before fitting RAW luminance to the JPEG aspect ratio.
inline bool cropForCapture(Plane& raw, int sensorWidth, int sensorHeight,
                           const std::array<int32_t,4>& crop, float zoom) {
    if (!raw.valid() || sensorWidth != raw.width*4 || sensorHeight != raw.height*4 ||
        !std::isfinite(zoom) || zoom < .99f || zoom > 5.01f) return false;
    const auto [x,y,w,h]=crop;
    if (x<0 || y<0 || w<32 || h<32 ||
        int64_t(x)+w>sensorWidth || int64_t(y)+h>sensorHeight) return false;
    float left=x,top=y,width=w,height=h;
    if (x==0 && y==0 && w==sensorWidth && h==sensorHeight) {
        if (zoom<=1.01f) return true;
        width=w/zoom;height=h/zoom;
        left=(w-width)*.5f;top=(h-height)*.5f;
    }
    const int outW=std::max(8,int(std::lround(width*.25f)));
    const int outH=std::max(8,int(std::lround(height*.25f)));
    Plane result{outW,outH,std::vector<float>(size_t(outW)*outH)};
    for (int j=0;j<outH;++j) for (int i=0;i<outW;++i) {
        const float sx=(left+(i+.5f)*width/outW)*.25f-.5f;
        const float sy=(top+(j+.5f)*height/outH)*.25f-.5f;
        result.data[size_t(j)*outW+i]=raw.sample(sx,sy);
    }
    raw=std::move(result);
    return true;
}

struct Warp {
    float dx=0,dy=0,a=1,b=0,c=0,d=1,k1=0,k2=0;
};

inline std::array<float,2> coordinate(const Plane& raw,const Plane& sdr,
                                      const Warp& w,float x,float y) {
    const float cx=(raw.width-1)*.5f,cy=(raw.height-1)*.5f;
    const float radius=std::max(cx,cy);
    const float fit=std::min(float(raw.width)/sdr.width,float(raw.height)/sdr.height);
    const float X=(x-(sdr.width-1)*.5f)*fit/radius;
    const float Y=(y-(sdr.height-1)*.5f)*fit/radius;
    const float r=X*X+Y*Y,f=1+w.k1*r+w.k2*r*r;
    return {cx+w.dx+radius*(w.a*X+w.b*Y)*f,cy+w.dy+radius*(w.c*X+w.d*Y)*f};
}

inline Plane feature(const Plane& in) {
    Plane out=in;
    for (int y=0;y<in.height;++y) for (int x=0;x<in.width;++x) {
        float total=0,sum2=0;
        for (int dy=-4;dy<=4;dy+=2) for (int dx=-4;dx<=4;dx+=2) {
            const float v=std::log(std::max(0.f,in.sample(x+dx,y+dy))+.008f);
            total+=v;sum2+=v*v;
        }
        float mean=total/25;
        out.data[size_t(y)*in.width+x]=(std::log(std::max(0.f,in.at(x,y))+.008f)-mean)/
                                      std::sqrt(std::max(0.f,sum2/25-mean*mean)+.015f);
    }
    return out;
}

inline float cost(const Plane& raw,const Plane& sdr,const Warp& w) {
    float sum=0;int n=0;
    const int step=std::max(2,std::min(sdr.width,sdr.height)/96);
    const int margin=std::max(8,std::min(sdr.width,sdr.height)/16);
    for (int y=margin;y<sdr.height-margin;y+=step)
        for (int x=margin;x<sdr.width-margin;x+=step) {
            auto p=coordinate(raw,sdr,w,x,y);
            float e=raw.sample(p[0],p[1])-sdr.at(x,y);
            // Reduce the effect of JPEG processing differences on the fit.
            sum+=std::sqrt(1+e*e/.09f)-1;
            ++n;
        }
    return n?sum/n:std::numeric_limits<float>::infinity();
}

inline Warp align(const Plane& raw,const Plane& sdr,float& fitCost) {
    const Plane r=feature(raw),s=feature(sdr);
    Warp w;
    fitCost=cost(r,s,w);
    std::array<float Warp::*,8> fields{&Warp::dx,&Warp::dy,&Warp::a,&Warp::b,
                                        &Warp::c,&Warp::d,&Warp::k1,&Warp::k2};
    const float dim=std::max(raw.width,raw.height);
    const std::array<float,8> steps{dim*.012f,dim*.012f,.015f,.008f,.008f,.015f,.04f,.025f};
    const std::array<float,8> bounds{dim*.035f,dim*.035f,.07f,.03f,.03f,.07f,.15f,.10f};
    for (float factor:{1.f,.5f,.25f,.125f}) {
        for (int pass=0;pass<6;++pass) {
            bool changed=false;
            for (size_t i=0;i<fields.size();++i) {
                const float center=(i==2||i==5)?1.f:0.f;
                const Warp old=w;
                for (int sign:{-1,1}) {
                    Warp next=old;
                    next.*fields[i]+=sign*factor*steps[i];
                    if (std::abs(next.*fields[i]-center)>bounds[i]) continue;
                    const float c=cost(r,s,next);
                    if (c<fitCost) { w=next;fitCost=c;changed=true; }
                }
            }
            if (!changed) break;
        }
    }
    return w;
}

struct GainMap {
    int width=0,height=0;
    std::vector<uint8_t> data;
    float scale=1, maxEv=0, fitCost=0, correlation=0;
    Warp warp{};
};

inline Plane downsample(const Plane& in,int width,int height) {
    Plane out{width,height,std::vector<float>(size_t(width)*height)};
    const float sx=float(in.width)/width,sy=float(in.height)/height;
    for(int y=0;y<height;++y)for(int x=0;x<width;++x) {
        const float left=x*sx,right=(x+1)*sx,top=y*sy,bottom=(y+1)*sy;
        float sum=0,weight=0;
        for(int j=int(top);j<int(std::ceil(bottom))&&j<in.height;++j)
            for(int i=int(left);i<int(std::ceil(right))&&i<in.width;++i) {
                const float w=(std::min(right,float(i+1))-std::max(left,float(i)))*
                              (std::min(bottom,float(j+1))-std::max(top,float(j)));
                if(w>0){sum+=in.at(i,j)*w;weight+=w;}
            }
        out.data[size_t(y)*width+x]=weight?sum/weight:0;
    }
    return out;
}

inline bool generate(const Plane& source,const Plane& sdr,GainMap& result) {
    if (!source.valid() || !sdr.valid()) return false;
    for (auto x:source.data) if (!std::isfinite(x) || x<0) return false;
    for (auto x:sdr.data) if (!std::isfinite(x) || x<0 || x>1.001f) return false;
    Plane reduced;
    if(source.width>sdr.width&&source.height>sdr.height&&
       int64_t(source.width)*sdr.height==int64_t(source.height)*sdr.width)
        reduced=downsample(source,sdr.width,sdr.height);
    const Plane& raw=reduced.valid()?reduced:source;
    GainMap g;
    g.width=sdr.width;g.height=sdr.height;
    if(sdr.width>=320&&sdr.height>=240&&raw.width==sdr.width&&raw.height==sdr.height) {
        const int shrink=std::max(2,sdr.width/200);
        const auto lowRaw=downsample(raw,raw.width/shrink,raw.height/shrink);
        const auto lowSdr=downsample(sdr,sdr.width/shrink,sdr.height/shrink);
        g.warp=align(lowRaw,lowSdr,g.fitCost);
        g.warp.dx*=float(raw.width)/lowRaw.width;
        g.warp.dy*=float(raw.height)/lowRaw.height;
    } else g.warp=align(raw,sdr,g.fitCost);
    std::vector<float> aligned(sdr.data.size()), ratios;
    std::vector<uint8_t> valid(sdr.data.size());
    double rs=0,ss=0,r2=0,s2=0,cross=0;size_t n=0;
    for(int y=0;y<sdr.height;++y) for(int x=0;x<sdr.width;++x) {
        const size_t i=size_t(y)*sdr.width+x;
        auto p=coordinate(raw,sdr,g.warp,x,y);
        if (p[0]<0||p[1]<0||p[0]>=raw.width-1||p[1]>=raw.height-1) continue;
        const float r=raw.sample(p[0],p[1]),s=sdr.data[i];
        aligned[i]=r;valid[i]=1;
        if(s>.2f&&s<.5f&&r>.02f&&r<.8f) ratios.push_back(s/r);
        const double a=std::log(r+.01f),b=std::log(s+.01f);
        rs+=a;ss+=b;r2+=a*a;s2+=b*b;cross+=a*b;++n;
    }
    if(n<sdr.data.size()/2||ratios.size()<std::max(size_t(32),n/1000)) return false;
    const double den=std::sqrt(std::max(0.,(n*r2-rs*rs)*(n*s2-ss*ss)));
    g.correlation=den>0?(n*cross-rs*ss)/den:0;
    // Refuse to invent HDR detail when the two images do not correspond.
    if(g.correlation<.75f) return false;
    auto m=ratios.begin()+ratios.size()/2;
    std::nth_element(ratios.begin(),m,ratios.end());
    g.scale=std::clamp(*m,1.f,4.f);
    g.maxEv=std::log2(g.scale);
    std::vector<float> gain(sdr.data.size());
    constexpr float off=1.f/64;
    for(size_t i=0;i<gain.size();++i) if(valid[i]) {
        const float target=aligned[i]*g.scale,s=sdr.data[i];
        const float weight=std::clamp((target-.65f)/.35f,0.f,1.f)*
                           std::clamp((s-.3f)/.35f,0.f,1.f);
        gain[i]=std::clamp(std::log2((target+off)/(s+off)),0.f,g.maxEv)*weight;
    }
    g.data.resize(gain.size());
    std::array<float,25> kernel{};
    for(int dy=-2;dy<=2;++dy) for(int dx=-2;dx<=2;++dx)
        kernel[size_t(dy+2)*5+dx+2]=std::exp(-(dx*dx+dy*dy)/2.42f);
    for(int y=0;y<sdr.height;++y) for(int x=0;x<sdr.width;++x) {
        float total=0,weight=0;
        for(int dy=-2;dy<=2;++dy) for(int dx=-2;dx<=2;++dx) {
            const int j=std::clamp(y+dy,0,sdr.height-1),i=std::clamp(x+dx,0,sdr.width-1);
            const float w=kernel[size_t(dy+2)*5+dx+2];
            total+=w*gain[size_t(j)*sdr.width+i];weight+=w;
        }
        g.data[size_t(y)*sdr.width+x]=g.maxEv>0?
            uint8_t(std::lround(std::clamp(total/weight/g.maxEv,0.f,1.f)*255)):0;
    }
    result=std::move(g);
    return true;
}

} // namespace pdx217::jpegr
