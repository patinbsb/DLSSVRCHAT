#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <array>
#include <stdexcept>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <vector>
#include "rs.h"
#include "d2_bootstrap.h"
#include "d2_correct.h"
#include "d2_validate.h"
#include "d2_finalize.h"
#include "d2_reconstruct.h"
#include "d2_overlay.h"
#include "d2_depthmask.h"
#include "d2_erasefill.h"
#include "d2_erasefinal.h"
#include "d2_expanddepth.h"
namespace d2gpu {
using Microsoft::WRL::ComPtr;
constexpr unsigned kReportWords=256;
using Result=std::array<uint32_t,kReportWords>;
inline void check(HRESULT hr,const char* text){if(FAILED(hr))throw std::runtime_error(text);}

struct Profiler {
 static constexpr int N=16;ComPtr<ID3D11Query> disjoint,t[N];bool on=false,open=false,fresh=false;int used=0;double sum[N]{};int count=0;
 std::vector<double> totals[2];
 static Profiler& get(){static Profiler p;return p;}
 void begin(ID3D11Device* dev,ID3D11DeviceContext* c){if(!on)return;if(!disjoint){D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};dev->CreateQuery(&q,&disjoint);q.Query=D3D11_QUERY_TIMESTAMP;for(auto& x:t)dev->CreateQuery(&q,&x);}c->Begin(disjoint.Get());open=true;fresh=false;used=0;mark(c);}
 void mark(ID3D11DeviceContext* c){if(open&&used<N)c->End(t[used++].Get());}
 static void summary(const char* label,std::vector<double>& v){if(v.empty()){printf(" %s 0",label);return;}std::sort(v.begin(),v.end());double m=0;for(double x:v)m+=x;printf(" %s %zu mean %.3f p95 %.3f max %.3f",label,v.size(),m/v.size(),v[(v.size()-1)*95/100],v.back());v.clear();}
 void end(ID3D11DeviceContext* c,const char* const* names){if(!open)return;mark(c);c->End(disjoint.Get());open=false;c->Flush();D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};while(c->GetData(disjoint.Get(),&dj,sizeof(dj),0)!=S_OK){}UINT64 v[N]{};for(int i=0;i<used;i++)while(c->GetData(t[i].Get(),&v[i],8,0)!=S_OK){}
  if(dj.Disjoint||!dj.Frequency)return;for(int i=1;i<used;i++)sum[i]+=double(v[i]-v[i-1])*1000/double(dj.Frequency);
  if(used>1)totals[fresh?1:0].push_back(double(v[used-1]-v[0])*1000/double(dj.Frequency));
  if(++count==120){printf("[profile]");for(int i=1;i<used;i++)printf(" %s %.3f",names[i]?names[i]:"?",sum[i]/count);printf(" ms\n");
   printf("[profile-split]");summary("new",totals[1]);summary("held",totals[0]);printf(" ms per eye\n");fflush(stdout);std::fill(std::begin(sum),std::end(sum),0.);count=0;}}
};

struct Buffer {ComPtr<ID3D11Buffer> resource;ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11UnorderedAccessView> uav;};
inline Buffer buffer(ID3D11Device* device,UINT count,const uint32_t* data=nullptr){
 Buffer b;D3D11_BUFFER_DESC desc{};desc.ByteWidth=count*4;desc.StructureByteStride=4;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
 std::vector<uint32_t> zeros;if(!data){zeros.assign(count,0);data=zeros.data();}
 D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data;check(device->CreateBuffer(&desc,&initial,&b.resource),"D4 GPU buffer");check(device->CreateShaderResourceView(b.resource.Get(),nullptr,&b.srv),"D4 buffer SRV");check(device->CreateUnorderedAccessView(b.resource.Get(),nullptr,&b.uav),"D4 buffer UAV");return b;
}

struct Observation {
 ComPtr<ID3D11Texture2D> snapshot,color,referenceColor,depth;
 std::array<uint32_t,64> referenceSource{};uint64_t referenceTick=0;int referenceX=0,referenceY=0,referenceW=0,referenceH=0;
 ComPtr<ID3D11ShaderResourceView> snapshotView,colorView,depthView;
 ComPtr<ID3D11UnorderedAccessView> colorUav,depthUav;
 ComPtr<ID3D11Texture2D> anomaly,overlay;ComPtr<ID3D11ShaderResourceView> anomalyView,overlayView;ComPtr<ID3D11UnorderedAccessView> anomalyUav,overlayUav;
 Buffer bytes,blocks,report;
 ComPtr<ID3D11Buffer> indirect;ComPtr<ID3D11UnorderedAccessView> indirectUav;ComPtr<ID3D11Buffer> staging;
 ComPtr<ID3D11Query> ready;
 ComPtr<ID3D11Query> timeBegin,timeEnd,disjoint;double gpuMs=0;
 Result result{};
 uint64_t submitted=0,generation=0,comparisonSequence=0;bool pending=false,complete=false,timed=false;
 UINT width=0,height=0,sourceSlice=0;uint32_t resourceIndex=0;bool maskSanitized=false;
};

struct Engine {
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext1> context;Buffer field;
 ComPtr<ID3D11Buffer> constants;UINT geometryWidth=0,geometryHeight=0;
 bool overlay=true,sanitizeMask=false,eraseFill=true,decodeSkip=true;
 uint32_t depthFlip=0;
 std::array<ComPtr<ID3D11ComputeShader>,10> shaders;

 void init(ID3D11Device* dev){
  if(device)return;device=dev;ComPtr<ID3D11DeviceContext> ctx;dev->GetImmediateContext(&ctx);check(ctx.As(&context),"D4 immediate context");
  uint32_t table[768];auto& f=d2rs::field();memcpy(table,f.exp.data(),512*4);memcpy(table+512,f.log.data(),256*4);field=buffer(dev,768,table);
  D3D11_BUFFER_DESC cb{};cb.ByteWidth=64;cb.Usage=D3D11_USAGE_DEFAULT;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;check(dev->CreateBuffer(&cb,nullptr,&constants),"D4 GPU constants");
  const void* code[]={g_d2_bootstrap,g_d2_correct,g_d2_validate,g_d2_finalize,g_d2_reconstruct,g_d2_overlay,g_d2_depthmask,g_d2_erasefill,g_d2_erasefinal,g_d2_expanddepth};
  size_t sizes[]={sizeof(g_d2_bootstrap),sizeof(g_d2_correct),sizeof(g_d2_validate),sizeof(g_d2_finalize),sizeof(g_d2_reconstruct),sizeof(g_d2_overlay),sizeof(g_d2_depthmask),sizeof(g_d2_erasefill),sizeof(g_d2_erasefinal),sizeof(g_d2_expanddepth)};
  for(int n=0;n<10;n++)check(dev->CreateComputeShader(code[n],sizes[n],nullptr,&shaders[n]),"D4 compute shader");
 }

 void allocate(Observation& o,UINT width,UINT height){
  o=Observation{};o.width=width;o.height=height;
  if(geometryWidth!=width||geometryHeight!=height){
   std::vector<uint32_t> table(768);auto& f=d2rs::field();memcpy(table.data(),f.exp.data(),512*4);memcpy(table.data()+512,f.log.data(),256*4);
   for(int band=0;band<16;band++){int bw=d2::bandWidth(width,band),left=(width-bw)/2;for(int y=d2::bandY(height,band);y<d2::bandY(height,band+1);y++)for(int x=left;x<left+bw;x++)table.push_back(y*width+x);}
   field=buffer(device.Get(),UINT(table.size()),table.data());geometryWidth=width;geometryHeight=height;
  }
  D3D11_TEXTURE2D_DESC d{};d.Width=width;d.Height=height;d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  check(device->CreateTexture2D(&d,nullptr,&o.snapshot),"D4 owned eye snapshot");D3D11_SHADER_RESOURCE_VIEW_DESC view{};view.Format=d.Format;view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;view.Texture2DArray.MipLevels=view.Texture2DArray.ArraySize=1;check(device->CreateShaderResourceView(o.snapshot.Get(),&view,&o.snapshotView),"D4 snapshot view");
  d.BindFlags|=D3D11_BIND_UNORDERED_ACCESS;check(device->CreateTexture2D(&d,nullptr,&o.color),"D4 decoded image");check(device->CreateShaderResourceView(o.color.Get(),&view,&o.colorView),"D4 color SRV");D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};uav.Format=d.Format;uav.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2DARRAY;uav.Texture2DArray.ArraySize=1;check(device->CreateUnorderedAccessView(o.color.Get(),&uav,&o.colorUav),"D4 color UAV");
  d.Format=DXGI_FORMAT_R32_FLOAT;check(device->CreateTexture2D(&d,nullptr,&o.depth),"D4 full-res decoded depth");view.Format=uav.Format=d.Format;check(device->CreateShaderResourceView(o.depth.Get(),&view,&o.depthView),"D4 depth SRV");check(device->CreateUnorderedAccessView(o.depth.Get(),&uav,&o.depthUav),"D4 depth UAV");
  d.Format=view.Format=uav.Format=DXGI_FORMAT_R8_UNORM;check(device->CreateTexture2D(&d,nullptr,&o.anomaly),"D4 anomaly");check(device->CreateShaderResourceView(o.anomaly.Get(),&view,&o.anomalyView),"D4 anomaly SRV");check(device->CreateUnorderedAccessView(o.anomaly.Get(),&uav,&o.anomalyUav),"D4 anomaly UAV");
  check(device->CreateTexture2D(&d,nullptr,&o.overlay),"D4 overlay");check(device->CreateShaderResourceView(o.overlay.Get(),&view,&o.overlayView),"D4 overlay SRV");check(device->CreateUnorderedAccessView(o.overlay.Get(),&uav,&o.overlayUav),"D4 overlay UAV");
  o.bytes=buffer(device.Get(),512); // 2 RS(255,239) codewords = 478 bytes
  d2::Geometry g{};UINT maxS=d2::geometry(int(width),int(height),g)?UINT(g.S):std::max<UINT>(1u,(width*height)/4u);
  o.blocks=buffer(device.Get(),maxS*2u); // [0..S-1] live blocks, [S..2S-1] erasefill scratch
  o.report=buffer(device.Get(),kReportWords);
  // Indirect dispatch args: [0..2] correct, [4..6] 2D pixel passes, [8..10] 1D block passes (48 bytes).
  D3D11_BUFFER_DESC args{};args.ByteWidth=48;args.Usage=D3D11_USAGE_DEFAULT;args.BindFlags=D3D11_BIND_UNORDERED_ACCESS;args.MiscFlags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS|D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;check(device->CreateBuffer(&args,nullptr,&o.indirect),"D4 dispatch arguments");D3D11_UNORDERED_ACCESS_VIEW_DESC argsView{};argsView.Format=DXGI_FORMAT_R32_TYPELESS;argsView.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;argsView.Buffer.NumElements=12;argsView.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;check(device->CreateUnorderedAccessView(o.indirect.Get(),&argsView,&o.indirectUav),"D4 argument UAV");
  D3D11_BUFFER_DESC stage{};stage.ByteWidth=kReportWords*4;stage.Usage=D3D11_USAGE_STAGING;stage.CPUAccessFlags=D3D11_CPU_ACCESS_READ;check(device->CreateBuffer(&stage,nullptr,&o.staging),"D4 compact staging");D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};check(device->CreateQuery(&q,&o.ready),"D4 completion query");q.Query=D3D11_QUERY_TIMESTAMP;check(device->CreateQuery(&q,&o.timeBegin),"D4 timestamp");check(device->CreateQuery(&q,&o.timeEnd),"D4 timestamp");q.Query=D3D11_QUERY_TIMESTAMP_DISJOINT;check(device->CreateQuery(&q,&o.disjoint),"D4 disjoint query");
 }

 void submit(Observation& o,ID3D11Texture2D* source,UINT subresource,const D3D11_BOX& box,bool allowMono,uint64_t generation,uint64_t tick,ID3D11ShaderResourceView* previous=nullptr,UINT previousWidth=0,UINT previousHeight=0,uint64_t sequence=0,bool measureTiming=true,ID3D11UnorderedAccessView* presentation=nullptr,uint32_t skipAllowed=0,uint32_t generationWord=0){
  if(!o.snapshot||o.width!=box.right-box.left||o.height!=box.bottom-box.top)allocate(o,box.right-box.left,box.bottom-box.top);
  o.maskSanitized=sanitizeMask;
  o.timed=measureTiming;if(o.timed){context->Begin(o.disjoint.Get());context->End(o.timeBegin.Get());}
  auto& profile=Profiler::get();profile.mark(context.Get());
  context->CopySubresourceRegion(o.snapshot.Get(),0,0,0,0,source,subresource,&box);profile.mark(context.Get());
  static const uint32_t depthQuant=[]{wchar_t t[16];return GetEnvironmentVariableW(L"D2_DEPTH_QUANT",t,16)?uint32_t(std::clamp(_wtoi(t),0,16)):0u;}();
  uint32_t cb[16]={o.width,o.height,0,(allowMono?1u:0u)|(eraseFill?0u:4u),previousWidth,previousHeight,uint32_t(d2::bandCapacity(int(o.width),int(o.height))),overlay?1u:0u,box.left,box.top,depthFlip,sanitizeMask?1u:0u,(skipAllowed&&decodeSkip)?1u:0u,generationWord,0u,depthQuant};
  context->UpdateSubresource(constants.Get(),0,nullptr,cb,0,0);auto constant=constants.Get();context->CSSetConstantBuffers(0,1,&constant);
  ID3D11ShaderResourceView* views[]={o.snapshotView.Get(),field.srv.Get()};context->CSSetShaderResources(0,2,views);context->CSSetShaderResources(3,1,&previous);
  auto argumentUav=o.indirectUav.Get(),depthUav=o.depthUav.Get(),anomalyUav=o.anomalyUav.Get();
  ID3D11UnorderedAccessView* barrier[8]{};

  // Passes 0..9: bootstrap, correct, validate, finalize, reconstruct, overlay, depthmask, erasefill, erasefinal, expanddepth.
  for(int n=0;n<10;n++){
   if(!eraseFill&&(n==7||n==8))continue;
   if(n)context->CSSetUnorderedAccessViews(0,8,barrier,nullptr);
   if(n==5){auto in=o.anomalyView.Get();context->CSSetShaderResources(5,1,&in);}
   if(n==6){auto in=o.overlayView.Get();context->CSSetShaderResources(4,1,&in);}
   ID3D11UnorderedAccessView* passUavs[8]={
    n>=4?o.blocks.uav.Get():o.bytes.uav.Get(),
    o.report.uav.Get(),
    o.colorUav.Get(),
    n==3?presentation:nullptr,
    (n==0||n==3)?argumentUav:nullptr,
    nullptr,
    depthUav,
    n==4?anomalyUav:(n==5?o.overlayUav.Get():nullptr)
   };
   context->CSSetUnorderedAccessViews(0,8,passUavs,nullptr);
   context->CSSetShader(shaders[n].Get(),nullptr,0);
   if(n==0)context->Dispatch(1,1,1);
   else if(n==1)context->DispatchIndirect(o.indirect.Get(),0);
   else if(n==2)context->Dispatch(2,1,1);
   else if(n==3)context->Dispatch(1,1,1);
   else if(n==4||n==5||n==9)context->DispatchIndirect(o.indirect.Get(),16);
   else context->DispatchIndirect(o.indirect.Get(),32);
   profile.mark(context.Get());
  }
  ID3D11UnorderedAccessView* none[8]{};context->CSSetUnorderedAccessViews(0,8,none,nullptr);
  ID3D11ShaderResourceView* nulls[2]{};context->CSSetShaderResources(0,2,nulls);
  ID3D11ShaderResourceView* noPrevious[3]{};context->CSSetShaderResources(3,3,noPrevious);
  context->CopyResource(o.staging.Get(),o.report.resource.Get());
  if(o.timed){context->End(o.timeEnd.Get());context->End(o.disjoint.Get());}
  context->End(o.ready.Get());o.pending=true;o.complete=false;o.submitted=tick;o.generation=generation;o.comparisonSequence=sequence;
 }

 bool poll(Observation& o){
  if(!o.pending)return o.complete;
  HRESULT hr=context->GetData(o.ready.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);if(hr==S_FALSE)return false;check(hr,"D4 GPU completion failed");
  D3D11_MAPPED_SUBRESOURCE mapped{};hr=context->Map(o.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return false;check(hr,"D4 compact result read");
  memcpy(o.result.data(),mapped.pData,kReportWords*4);context->Unmap(o.staging.Get(),0);
  UINT64 begin=0,end=0;D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};
  if(o.timed&&context->GetData(o.timeBegin.Get(),&begin,sizeof(begin),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&context->GetData(o.timeEnd.Get(),&end,sizeof(end),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&context->GetData(o.disjoint.Get(),&timing,sizeof(timing),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&!timing.Disjoint&&timing.Frequency)
   o.gpuMs=double(end-begin)*1000/timing.Frequency;
  o.pending=false;o.complete=true;return true;
 }
};
}
