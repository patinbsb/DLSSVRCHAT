#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include "rs.h"
namespace d2 {
using Words=std::array<uint32_t,64>;
inline float number(uint32_t n){float f;memcpy(&f,&n,4);return f;}
inline uint32_t hash(const Words& w){uint32_t h=2166136261u;for(int n=0;n<63;n++)h=(h^w[n])*16777619u;return h;}
struct Image {int w=0,h=0;std::vector<uint8_t> rgba;};
struct Packet {Words words;float view[16],projection[16];float flip,time;};
struct Carrier {int eye=0,w=0,h=0,x=0,y=0,cw=0,ch=0;bool flipped=false;Packet source,destination;Image color;uint32_t checksum=0,correctedBytes=0;};
inline Packet packet(const Words& w){
 if(w[0]!=0x3143444b||w[1]!=1||w[2]!=256||w[3]>2||w[4]>1||w[5]||w[6]!=64||w[7]!=32||w[58]>1||w[61]||w[62]||hash(w)!=w[63])throw std::runtime_error("KDC1 integrity/contract failed");
 if((w[3]==2)!=(w[4]==0))throw std::runtime_error("KDC1 stereo attribution disagrees");
 Packet p{};p.words=w;for(int n=0;n<16;n++){p.view[n]=number(w[8+n]);p.projection[n]=number(w[24+n]);}
 for(int n=8;n<58;n++)if(!std::isfinite(number(w[n])))throw std::runtime_error("Nonfinite metadata");
 p.flip=number(w[44]);p.time=number(w[53]);if(std::abs(std::abs(p.flip)-1)>.001f)throw std::runtime_error("Unknown projection orientation");return p;
}
// Band layout: sixteen centred bands inside the measured headset masks (the symbol order of the native carrier).
inline int bandWidth(int w,int band){static const int units[8]={400,540,620,700,770,830,850,850};return (w*units[band<8?band:15-band]/1000)&~1;}
inline int bandY(int h,int band){int margin=h/20;return margin+(band*(h-2*margin)+15)/16;}
inline size_t bandCapacity(int w,int h){size_t count=0;for(int b=0;b<16;b++)count+=size_t(bandWidth(w,b))*(bandY(h,b+1)-bandY(h,b));return count;}
inline const std::vector<size_t>& bandIndices(int w,int h){
 static thread_local int lastW=0,lastH=0;static thread_local std::vector<size_t> indices;
 if(w!=lastW||h!=lastH){indices.clear();indices.reserve(bandCapacity(w,h));
  for(int b=0;b<16;b++){int width=bandWidth(w,b),x0=(w-width)/2;for(int y=bandY(h,b);y<bandY(h,b+1);y++)for(int x=x0;x<x0+width;x++)indices.push_back((size_t(y)*w+x)*4+3);}
  lastW=w;lastH=h;
 }return indices;
}
inline size_t bandSymbolIndex(int w,int h,size_t symbol,bool flip=false){
 const auto& indices=bandIndices(w,h);if(symbol>=indices.size())throw std::runtime_error("Banded carrier capacity exceeded");
 size_t index=indices[symbol];if(flip){size_t pixel=index/4,y=pixel/w,x=pixel%w;return ((h-1-y)*w+x)*4+3;}return index;
}
// Half floats (the depth samples) and the fill symbol.
inline float halfToFloat(uint16_t v){
 uint32_t sign=uint32_t(v>>15)<<31,exponent=(v>>10)&31,mantissa=v&1023,bits;
 if(exponent==0){if(!mantissa)bits=sign;else{int e=-1;do{e++;mantissa<<=1;}while(!(mantissa&1024));bits=sign|uint32_t(127-15-e)<<23|(mantissa&1023)<<13;}}
 else if(exponent==31)bits=sign|0x7f800000u|mantissa<<13;else bits=sign|(exponent+127-15)<<23|mantissa<<13;
 float f;memcpy(&f,&bits,4);return f;
}
inline uint16_t floatToHalf(float f){
 uint32_t x;memcpy(&x,&f,4);uint32_t sign=(x>>16)&0x8000;int exponent=int((x>>23)&255)-127+15;uint32_t mantissa=x&0x7fffff;
 if(exponent<=0){if(exponent<-10)return uint16_t(sign);mantissa|=0x800000;uint32_t shift=uint32_t(14-exponent);uint32_t half=mantissa>>shift;if((mantissa>>(shift-1))&1)half++;return uint16_t(sign|half);}
 if(exponent>=31)return uint16_t(sign|0x7c00);uint32_t half=sign|uint32_t(exponent)<<10|(mantissa>>13);if(mantissa&0x1000)half++;return uint16_t(half);
}
// Fill symbol: varies with the pixel, so a constant-opacity overlay blended over it cannot
// land on valid symbols everywhere (the avatar shader's FillAlpha matches).
inline uint8_t fillAlpha(int x,int y){return uint8_t(8+16*((x*3+y*5)&15));}
#include "carrier_native.h"
// CPU decode of a native eye picture (offline tools and tests; the live bridge decodes on the GPU).
inline Native decode(const Image& im,bool allowMonoTest=false){
 if(im.w<256||im.h<1||im.rgba.size()!=size_t(im.w)*im.h*4)throw std::runtime_error("Invalid eye image");
 for(bool flip:{false,true}){Header h{};if(bootstrap(im,flip,h))return decodeNative(im,flip,h,allowMonoTest);}
 throw std::runtime_error("No DLSSFLOW4 D4N1 carrier");
}
struct M3 {double a[9]{};double& at(int r,int c){return a[r*3+c];}double at(int r,int c)const{return a[r*3+c];}};
inline M3 multiply(M3 a,M3 b){M3 o;for(int r=0;r<3;r++)for(int c=0;c<3;c++)for(int k=0;k<3;k++)o.at(r,c)+=a.at(r,k)*b.at(k,c);return o;}
inline M3 inverse(M3 m){double a=m.a[0],b=m.a[1],c=m.a[2],d=m.a[3],e=m.a[4],f=m.a[5],g=m.a[6],h=m.a[7],i=m.a[8];double det=a*(e*i-f*h)-b*(d*i-f*g)+c*(d*h-e*g);if(std::abs(det)<1e-12)throw std::runtime_error("Singular camera matrix");M3 o{{e*i-f*h,c*h-b*i,b*f-c*e,f*g-d*i,a*i-c*g,c*d-a*f,d*h-e*g,b*g-a*h,a*e-b*d}};for(auto& v:o.a)v/=det;return o;}
// Measured jitter: the sub-pixel part of the projection's principal-point offset, in source
// pixels (x as -P02*w/2, y as P12*h/2). v7 adds an integer-pixel lens shift that recentres the
// camera on the headset envelope; it is part of the nominal camera, not of the jitter.
inline std::array<double,2> jitter(const Packet& p,int w,int h){
 double x=-p.projection[2]*w*.5,y=p.projection[6]*h*.5;return {{x-std::round(x),y-std::round(y)}};
}
// v12: the jitter NGX expects. NGX takes the sub-pixel principal-point offset in its input's pixel
// axes (x right, y down). Through pixelCamera that point lies at column w/2 (1 - P02) and at
// row h/2 (1 + flip P12), so y carries the projection's orientation. Unity renders the source cameras
// into textures with a flipped GPU projection (flip = -1, live and fixture). Until v12, y was passed
// as P12 h/2, mirrored. Offline (tests/v12_quality_test.cpp sign) mirrored y cost 5.3 dB in the
// centre on a still head.
inline std::array<double,2> dlssJitter(const Packet& p,int w,int h){auto j=jitter(p,w,h);return {{j[0],p.flip<0?-j[1]:j[1]}};}
inline M3 pixelCamera(const Packet& p,int w,int h,int cropY,bool unjittered){
 auto j=jitter(p,w,h);double p02=unjittered?p.projection[2]+2*j[0]/w:p.projection[2],p12=unjittered?p.projection[6]-2*j[1]/h:p.projection[6];
 M3 proj{{p.projection[0],p.projection[1],p02,p.projection[4],p.projection[5],p12,0,0,-1}};
 M3 pixel{{w*.5,0,w*.5,0,-h*.5*p.flip,h*.5-cropY,0,0,1}};return multiply(pixel,proj);
}
inline M3 rotation(const Packet& p){M3 o;for(int r=0;r<3;r++)for(int c=0;c<3;c++)o.at(r,c)=p.view[r*4+c];return o;}
inline M3 mapping(const Packet& from,const Packet& to,int fw,int fh,int fy,int tw,int th,int ty,bool unjittered,bool fromUnjittered=true){return multiply(multiply(multiply(pixelCamera(to,tw,th,ty,unjittered),rotation(to)),inverse(rotation(from))),inverse(pixelCamera(from,fw,fh,fy,unjittered&&fromUnjittered)));}
inline std::array<double,2> project(M3 h,double x,double y){double z=h.a[6]*x+h.a[7]*y+h.a[8];if(z<=1e-6)throw std::runtime_error("Projection crosses camera plane");return {{(h.a[0]*x+h.a[1]*y+h.a[2])/z,(h.a[3]*x+h.a[4]*y+h.a[5])/z}};}
// Full camera motion for a pixel p of `from` with linear eye depth z (metres):
// previous pixel (homogeneous) q = z * G * p + g, G = K_to R_to R_from^-1 K_from^-1 (the
// rotation-only mapping) and g = K_to (t_to - R_to R_from^-1 t_from). z -> infinity gives G.
// Both cameras are nominal (unjittered); view rows hold R | t (Unity worldToCameraMatrix).
inline void cameraMotion(const Packet& from,const Packet& to,int w,int h,int cropY,M3& G,std::array<double,3>& g){
 G=mapping(from,to,w,h,cropY,w,h,cropY,true);M3 a=multiply(rotation(to),inverse(rotation(from)));double b[3];
 for(int r=0;r<3;r++){b[r]=to.view[r*4+3];for(int k=0;k<3;k++)b[r]-=a.at(r,k)*from.view[k*4+3];}
 M3 k=pixelCamera(to,w,h,cropY,true);for(int r=0;r<3;r++){g[r]=0;for(int c=0;c<3;c++)g[r]+=k.at(r,c)*b[c];}
}
}
