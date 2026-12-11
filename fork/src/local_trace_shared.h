#pragma once
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include <cstring>
#include <cmath>
#ifndef VU_LOCAL_TRACE_NAME
#define VU_LOCAL_TRACE_NAME L"Local\\vrupscale.local-motion.v1"
#endif
namespace localtrace {
constexpr uint32_t Magic=0x314c4d56, Ring=1024, Points=9;
#pragma pack(push,8)
struct Sample {float x,y,dx,dy,gradient;};
struct Packet {
 volatile LONG serial;int32_t stream,slice,side;uint32_t width,height;
 double drawSec,readSec;uint64_t texture,frame;uint32_t generation,count,producer;
 Sample samples[Points];
};
struct Shared {uint32_t magic,size;volatile LONG total,enabled,tick;uint32_t generation;volatile LONG drops;uint32_t producer,targetPid,reserved;Packet entries[Ring];};
#pragma pack(pop)
static_assert(sizeof(Packet)==248,"local ABI");
static_assert(sizeof(Shared)==40+248*Ring,"local ABI");
inline bool Active(const Shared* s){return s && s->magic==Magic && s->size==sizeof(*s) && s->enabled && (!s->targetPid || s->targetPid==GetCurrentProcessId()) && GetTickCount()-DWORD(s->tick)<2000;}
inline bool Publish(Shared* s,const Packet& source){
 if(!Active(s) || source.generation!=s->generation)return false;
 uint32_t serial=uint32_t(s->total)+1;auto& out=s->entries[(serial-1)%Ring];
 InterlockedExchange(&out.serial,0);std::memcpy((char*)&out+4,(const char*)&source+4,sizeof(Packet)-4);
 out.producer=GetCurrentProcessId();MemoryBarrier();InterlockedExchange(&out.serial,LONG(serial));InterlockedExchange(&s->total,LONG(serial));s->producer=GetCurrentProcessId();return true;
}
struct Writer {
 HANDLE map=nullptr;Shared* shared=nullptr;DWORD tried=0;
 bool ActiveNow(){
  if(!shared && GetTickCount()-tried>=1000){tried=GetTickCount();map=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,VU_LOCAL_TRACE_NAME);
   if(map){shared=(Shared*)MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,sizeof(Shared));if(!shared){CloseHandle(map);map=nullptr;}}}
  return Active(shared);
 }
 void Drop(){if(ActiveNow())InterlockedIncrement(&shared->drops);}
 ~Writer(){if(shared)UnmapViewOfFile(shared);if(map)CloseHandle(map);}
};
inline float Half(uint16_t h){
 uint32_t sign=uint32_t(h&0x8000)<<16,e=(h>>10)&31,m=h&1023,bits;
 if(!e){float v=std::ldexp(float(m),-24);return sign?-v:v;}
 bits=sign | (e==31?0x7f800000u:((e+112)<<23)) | (m<<13);float v;std::memcpy(&v,&bits,4);return v;
}
inline HRESULT CreateStage(ID3D11Device* dev,ID3D11Texture2D** output){
 D3D11_TEXTURE2D_DESC d{};d.Width=Points;d.Height=1;d.MipLevels=1;d.ArraySize=2;d.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
 d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;return dev->CreateTexture2D(&d,nullptr,output);
}
// Snap to cells actually written by LK; arbitrary texture cells may be stale.
inline bool CopyGrid(ID3D11DeviceContext* ctx,ID3D11Texture2D* source,ID3D11Texture2D* stage,
 const UINT cells[4],UINT step,UINT slices,Sample samples[Points]){
 if(!cells[2] || !cells[3] || !step || !slices || slices>2)return false;
 D3D11_TEXTURE2D_DESC d;source->GetDesc(&d);
 if(d.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT || d.ArraySize<slices)return false;
 UINT xs[Points],ys[Points];
 for(UINT y=0;y<3;++y)for(UINT x=0;x<3;++x){UINT i=y*3+x;
  xs[i]=cells[0]+((cells[2]-1)*(x+1)/4)*step;ys[i]=cells[1]+((cells[3]-1)*(y+1)/4)*step;
  if(xs[i]>=d.Width || ys[i]>=d.Height)return false;
  samples[i]={float((xs[i]+.5f)*8-.5f),float((ys[i]+.5f)*8-.5f),0,0,0};
 }
 for(UINT z=0;z<slices;++z)for(UINT i=0;i<Points;++i){D3D11_BOX box={xs[i],ys[i],0,xs[i]+1,ys[i]+1,1};
  ctx->CopySubresourceRegion(stage,z,i,0,0,source,z,&box);}
 return true;
}
inline bool ReadGrid(ID3D11DeviceContext* ctx,ID3D11Texture2D* stage,UINT slice,Sample samples[Points]){
 D3D11_MAPPED_SUBRESOURCE m{};
 if(FAILED(ctx->Map(stage,slice,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m)))return false;
 const auto* data=(const uint16_t*)m.pData;
 for(UINT i=0;i<Points;++i){samples[i].dx=Half(data[4*i]);samples[i].dy=Half(data[4*i+1]);samples[i].gradient=Half(data[4*i+2]);}
 ctx->Unmap(stage,slice);return true;
}
}
