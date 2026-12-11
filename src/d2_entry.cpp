#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <shlobj.h>
#include <map>
#include <mutex>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <deque>
#ifndef D2_BRIDGE_REVISION
#define D2_BRIDGE_REVISION "dev"
#endif
#include "carrier.h"
#include "build_defaults.h"
#include "dlss_bridge.h"
#include "d2_warp.h"
#include "d2_warpAdvanced.h"
#include "d2_sharpenWarp.h"
#include "d2_clean.h"
#include "picture.h"
#include "unjitter.h"
#include "native_eye.h"
using Microsoft::WRL::ComPtr;
#include "d2_state.h"
#include "d2_gpu.h"
#include "d2_present.h"
#include "d2_evidence.h"
#include "d2_draw_timing.h"
#include "d2_record.h"
#include "d2r_shrinkArray.h"
extern "C" int vb_eval(const VbDlssDesc*,char*,int);
int vb_eval_depth(const VbDlssDesc*,const VbDepthMotion*,char*,int);
extern "C" void vb_release(ID3D11Device*,uint64_t);
extern "C" int vb_state(ID3D11Device*);
extern "C" int vb_stats(ID3D11Device*,VbStats*,int);
extern "C" int vb_preset_override();
namespace {
bool offline();int replayMode=2;
void ck(HRESULT h,const char* what){if(FAILED(h))throw std::runtime_error(what);}
struct Slot;
struct Host {
 ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext1> context;ComPtr<ID3D11ComputeShader> warp,warpAdvanced,sharpenWarp;
 int mirrorReproj=1,adaptiveFoveate=0,adaptiveDensity=0,adaptiveTargetFps=80;
 float adaptiveFoveaCur=.65f,adaptiveDensityCur=1.f;uint64_t adaptiveFoveaAt=0,adaptiveDensityAt=0;
 Slot* eyeSlot[2]{};
 ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11SamplerState> sampler;
 d2gpu::Engine gpu;ComPtr<ID3D11ComputeShader> present,clean;ComPtr<ID3D11Buffer> cleanConstants;
 uint64_t eyeReady[2]{},freshMs=40;double originGuard=.30;d2gpu::Buffer pairGpu;
 bool reportPending=false;std::unique_ptr<d2evidence::Session> evidence;uint64_t commandAt=0,testCommand=0,saveCommand=0,statusAt=0;
 bool iniParsed=false,iniHasFile=false;FILETIME iniWriteTime{};DWORD iniFileSize=0;std::wstring iniPathLast;
 d2draw::Log drawLog;
 int dlssPreset=0,dlssQuality=0;bool overlay=true,uiDlss=true,uiGuard=true;
 float motionReject=.25f;int motionBiasThreshold=20,motionBiasRamp=40;
 float uiBiasSpeed=.25f;
 int ownBodyMotion=1,ownBodyEye=3;float ownBodySpeed=.8f;
 float foveate=.65f,foveaMargin=.02f,foveaBand=.05f,foveaJitter[2]{-1.f,-1.f};
 int warpFilter=6; // Sharper cubic default
 bool supersampling=false,skipOlderDraws=true,autoExposure=true,floatOutput=true,logging=false;
 int debugOverlay=0,debugTiming=0;
 float sharpen=.65f;
 VbStats statsBase{};double dlssGpuMs=0,dlssPrepareMs=0,dlssStoreMs=0;int dlssSamples=0;
 d2picture::State picture;int pictureHintW=0,pictureHintH=0;
 bool unjitter=true;int unjitterOffset=0;uint64_t unjittered=0;
 struct Unjitter{bool active=false;float m[3][4]{};int64_t slot=0;float px=0,py=0;} uj;
 d2::Packet eyePacket[2]{};bool haveEye[2]{};d2u::Cant cant;
 d2rec::State rec;
};
struct Slot {
 double nativeTime=-1,nativeJitterX=0,nativeJitterY=0;uint64_t nativeFrames=0;double maskDeadFraction=0,depthFarShare=0;uint32_t nativeDepthWord=0,nativeDestDepthWord=0;
 ComPtr<ID3D11Texture2D> color,flow,result;
 ComPtr<ID3D11ShaderResourceView> colorView,flowView,resultView,resultLinearView,ctrlView;
 ComPtr<ID3D11UnorderedAccessView> resultUav,colorUav;
 bool floatOutput=false,maskSanitized=false;
 double outputDensity=1;int outputFilter=6;
 ComPtr<ID3D11Texture2D> postWarp[2];
 ComPtr<ID3D11ShaderResourceView> postWarpView[2];
 ComPtr<ID3D11UnorderedAccessView> postWarpUav[2];
 UINT postWarpW=0,postWarpH=0;
 ComPtr<ID3D11Texture2D> cleanPrev;ComPtr<ID3D11ShaderResourceView> cleanPrevView;bool cleanValid=false;
 ComPtr<ID3D11Buffer> ctrl;
 int w=0,h=0,ow=0,oh=0,eye=-1,lastMode=0;
 UINT sourceWidth=0,sourceHeight=0,sourceFormat=0;UINT textureWidth=0,textureHeight=0;bool pictureVerified=false;uint32_t alphaTop=0,alphaBottom=0;bool probeRead=false;
 bool active=false,havePacket=false,historyValid=false;
 bool rejectionLatched=false;
 std::string rejection;
 uint64_t readAttempts=0,latchedBypasses=0,lastFreshTick=0;
 double frameIntervalMs=20.0;
 double readMs=0,decodeMs=0,processMs=0;
 d2::Words last{};d2::Packet previous{},lastAcceptedDest{};
 std::array<d2gpu::Observation,4> observations;
 d2gpu::Buffer previousGpu,presentationGpu;
 uint64_t resourceRotations=0,generationDrops=0,expiredObservations=0,lastDiscardGeneration=0;
 uint64_t generation=1,submitted=0,ngxCount=0,rejectedCount=0,correctedCount=0,queueDrops=0;
 uint64_t lastStatusTick=0;uint64_t gpuSampleAt=0,gpuSamples=0;double decoderGpuMs=0;uint64_t acceptedCount=0,acceptedSequence=0;uint32_t imageHash=0;double originError=0,coverageMargin=0,observationAge=0;
 int gpuMode=-1;uint64_t presented=0,fallback=0;uint32_t presentationReason=0;
 bool physFlip=false;
 struct Cadence{uint64_t submitted,polled;uint32_t resource;float sourceTime,destinationTime,referenceTime;uint32_t outcome,presentation;};
 std::vector<ID3D11Resource*> warpedProxies;uint64_t warpedGeneration=~0ull,skippedDraws=0,decodeSkippedDraws=0;
 uint64_t newFrames=0;
 uint64_t colorVersion=1,referenceSharedVersion=0;ComPtr<ID3D11Texture2D> referenceShared;std::vector<ComPtr<ID3D11Texture2D>> referencePool;
 std::deque<Cadence> cadence;std::vector<ID3D11Resource*> resourceIds;
 float ownBodySpeed=0;
 uint64_t outcomes[12]{},presentationReasons[5]{},heldPresented=0,filledPresented=0,depthPresented=0;UINT carrierRect[4]{},referenceDepth[4]{};ComPtr<ID3D11Texture2D> depthCopy;
 ComPtr<ID3D11Texture2D> oracleDepth;ComPtr<ID3D11ShaderResourceView> oracleDepthView;float oracleTime=-1;int oracleW=0,oracleH=0;ComPtr<ID3D11ShaderResourceView> depthCopyView;
 ComPtr<ID3D11Texture2D> overlayCopy;ComPtr<ID3D11ShaderResourceView> overlayCopyView;
 int carrierVersion=0,depthStep=0,motionMode=0;bool depthValid=false;uint64_t depthFrames=0;
 std::array<float,9> fallbackMap{};bool haveFallbackMap=false;uint64_t fallbackGeneration=0,stallSeenTick=0;uint32_t referenceDestinationTime=0;
 struct TickTimer{ComPtr<ID3D11Query> disjoint,begin,end;bool pending=false;};TickTimer tickTimer;double tickGpuMs=0,tickGpuSum=0;uint64_t tickSamples=0,tickAt=0;
 int presetUsed=0;UINT dlssOutW=0,dlssOutH=0,proxyW=0,proxyH=0;uint64_t overlayPixels=0,overlayFrames=0;
 uint32_t carrierVersionSeen=0,carrierClasses[4]{},edgeBlocks=0,damagedSamples=0,damagedFilled=0,damagedClassCopy=0;
 uint32_t dbgHistory=0;uint64_t dbgLastQpc=0,dbgLastSeq=0;
 int cropX=0,cropY=0,fullW=0,fullH=0;bool d4x1Present=false;float avatarScale=1.f;ComPtr<ID3D11Resource> sourceIdentity;std::array<uint32_t,17> sourceSignature{};UINT sourceSlice=0;uint64_t lastPresentationTick=0,fallbackObservationMs=0;
};
struct Cb {float matrix[3][4];UINT out[4],src[4],sizes[4],flags[4],carrier[4],depth[4],overlay[4];float unjitter[3][4];UINT debug[4];}; // (debug: d2_warp.hlsl Debug, 2026-11-30)
std::map<ID3D11Device*,Host> hosts;
std::map<std::pair<ID3D11Device*,uint64_t>,Slot> slots;
std::mutex mutex;
d2u::Link link; // pose-jitter phase B: compositor ticks and the driver's schedule
using Steady=std::chrono::steady_clock;
double milliseconds(Steady::time_point start){return std::chrono::duration<double,std::milli>(Steady::now()-start).count();}
struct ReadTimer {double& value;Steady::time_point start=Steady::now();explicit ReadTimer(double& v):value(v){}~ReadTimer(){value=milliseconds(start);}};
const std::wstring& folder(){
 static const std::wstring d=[]{wchar_t p[MAX_PATH];if(FAILED(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,SHGFP_TYPE_CURRENT,p)))throw std::runtime_error("Cannot locate local application data");std::wstring out=std::wstring(p)+L"\\DLSSVRCHAT";CreateDirectoryW(out.c_str(),nullptr);return out;}();
 return d;
}
int mode(){static ULONGLONG at=0;static int value=2;auto now=GetTickCount64();if(now-at>250){value=GetPrivateProfileIntW(L"DLSSFLOW3",L"mode",2,(folder()+L"\\control.ini").c_str());at=now;}return value==2?2:0;} // 0 Original, 2 DLSS (DLSSFLOW3 has no bilinear mode)
void status(const char* message,int eye,int selected,bool evaluated,const Slot* diagnostic=nullptr){
 static ULONGLONG at=0;static unsigned long long evaluations=0,accepted=0;if(evaluated)evaluations++;if(eye>=0)accepted++;
 auto now=GetTickCount64();if(now-at<500)return;at=now;
 try{std::string safe;for(const char* p=message;*p;p++){if(*p=='"'||*p=='\\')safe+='\\';if(static_cast<unsigned char>(*p)>=32)safe+=*p;}
 auto path=folder()+(offline()?L"\\replay-status.json":L"\\status.json"),tmp=path+L".tmp";std::ofstream f{std::filesystem::path(tmp)};
 f<<"{\"message\":\""<<safe<<"\",\"eye\":"<<eye<<",\"mode\":"<<selected<<",\"ngxEvaluations\":"<<evaluations<<",\"acceptedCallbacks\":"<<accepted<<",\"sourceWidth\":"<<(diagnostic?diagnostic->sourceWidth:0)<<",\"sourceHeight\":"<<(diagnostic?diagnostic->sourceHeight:0)<<",\"sourceFormat\":"<<(diagnostic?diagnostic->sourceFormat:0)<<",\"alphaProbeRead\":"<<(diagnostic&&diagnostic->probeRead?"true":"false")<<",\"alphaTop\":"<<(diagnostic?diagnostic->alphaTop:0)<<",\"alphaBottom\":"<<(diagnostic?diagnostic->alphaBottom:0)<<",\"rejectionLatched\":"<<(diagnostic&&diagnostic->rejectionLatched?"true":"false")<<",\"readAttempts\":"<<(diagnostic?diagnostic->readAttempts:0)<<",\"latchedBypasses\":"<<(diagnostic?diagnostic->latchedBypasses:0)<<",\"readMs\":"<<(diagnostic?diagnostic->readMs:0)<<",\"decodeMs\":"<<(diagnostic?diagnostic->decodeMs:0)<<",\"processMs\":"<<(diagnostic?diagnostic->processMs:0)<<",\"tick\":"<<now<<",\"guides\":\"measured jitter; camera rotation only; no verified depth or object vectors\"}";f.close();MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING);
 }catch(...){}
}
Host& host(ID3D11Device* dev){auto& h=hosts[dev];if(h.dev)return h;h.dev=dev;ComPtr<ID3D11DeviceContext> c;dev->GetImmediateContext(&c);ck(c.As(&h.context),"D3D11.1 context unavailable");
 ck(dev->CreateComputeShader(g_d2_warp,sizeof(g_d2_warp),nullptr,&h.warp),"Warp shader");D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(Cb);b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ck(dev->CreateBuffer(&b,nullptr,&h.constants),"Warp constants");
 D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.MaxLOD=D3D11_FLOAT32_MAX;ck(dev->CreateSamplerState(&s,&h.sampler),"Warp sampler");return h;
}
void postWarpResources(Host& h,Slot& slot,UINT w,UINT height);
// groupsW, groupsH: the threads to run when the output is not b.out's size (the record warp, d2_record_ops.h).
void dispatch(Host& h,ID3D11ShaderResourceView* input,ID3D11UnorderedAccessView* output,const Cb& b,Slot* post=nullptr,UINT groupsW=0,UINT groupsH=0){
 // Every picture the bridge writes goes through here, so the display un-jitter covers them all.
 Cb constants=b;if(h.uj.active)memcpy(constants.unjitter,h.uj.m,sizeof(constants.unjitter));
 const bool advanced=b.overlay[1]>4||b.overlay[2]||post;
 if(advanced&&!h.warpAdvanced)ck(h.dev->CreateComputeShader(g_d2_warpAdvanced,sizeof(g_d2_warpAdvanced),nullptr,&h.warpAdvanced),"Advanced warp shader");
 SavedState state(h.context.Get());auto c=h.context.Get();c->UpdateSubresource(h.constants.Get(),0,nullptr,&constants,0,0);ID3D11Buffer* cb=h.constants.Get();auto sm=h.sampler.Get();c->CSSetShader(advanced?h.warpAdvanced.Get():h.warp.Get(),nullptr,0);c->CSSetConstantBuffers(0,1,&cb);c->CSSetSamplers(0,1,&sm);c->CSSetShaderResources(0,1,&input);
 const UINT groupsX=((groupsW?groupsW:b.out[2])+7)/8,groupsY=((groupsH?groupsH:b.out[3])+7)/8;
 if(!post){
  c->CSSetUnorderedAccessViews(0,1,&output,nullptr);
  c->Dispatch(groupsX,groupsY,1);
  return;
 }
 postWarpResources(h,*post,b.out[2],b.out[3]);
 ID3D11UnorderedAccessView* targets[]={post->postWarpUav[0].Get(),post->postWarpUav[1].Get()};
 c->CSSetUnorderedAccessViews(0,2,targets,nullptr);
 c->Dispatch(groupsX,groupsY,1);
 ID3D11UnorderedAccessView* none[2]{};
 c->CSSetUnorderedAccessViews(0,2,none,nullptr);
 auto warped=post->postWarpView[0].Get(),fill=post->postWarpView[1].Get();
 c->CSSetShaderResources(0,1,&warped);
 c->CSSetShaderResources(5,1,&fill);
 c->CSSetUnorderedAccessViews(0,1,&output,nullptr);
 c->CSSetShader(h.sharpenWarp.Get(),nullptr,0);
 c->Dispatch(groupsX,groupsY,1);
}
void raw(Host& h,const VbDlssDesc& d){
 ComPtr<ID3D11Resource> r;d.source->GetResource(&r);ComPtr<ID3D11Texture2D> t;ck(r.As(&t),"Source is not a texture");D3D11_TEXTURE2D_DESC desc;t->GetDesc(&desc);Cb b{};b.out[0]=d.outX;b.out[1]=d.outY;b.out[2]=d.outW;b.out[3]=d.outH;b.src[0]=d.srcX;b.src[1]=d.srcY;b.src[2]=d.srcW;b.src[3]=d.srcH;b.sizes[0]=desc.Width;b.sizes[1]=desc.Height;b.sizes[2]=d.srcSlice;b.sizes[3]=d.proxySlice;b.flags[1]=d.xform;dispatch(h,d.source,d.proxy,b);
}
bool captureRequested(){
 static ULONGLONG checked=0;auto now=GetTickCount64();if(now-checked<500)return false;checked=now;
 auto path=folder()+(offline()?L"\\replay-eye-capture.request":L"\\eye-capture.request");
 return DeleteFileW(path.c_str())!=0;
}
void texture(Host& h,int w,int height,DXGI_FORMAT format,ComPtr<ID3D11Texture2D>& t,ComPtr<ID3D11ShaderResourceView>& view,ComPtr<ID3D11UnorderedAccessView>* uav=nullptr,const void* data=nullptr,int pitch=0,ComPtr<ID3D11ShaderResourceView>* linear=nullptr){
 D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=height;d.ArraySize=d.MipLevels=1;d.Format=linear?DXGI_FORMAT_R8G8B8A8_TYPELESS:format;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(uav?D3D11_BIND_UNORDERED_ACCESS:0);D3D11_SUBRESOURCE_DATA init{data,UINT(pitch),0};ck(h.dev->CreateTexture2D(&d,data?&init:nullptr,&t),"D2 texture");
 D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=format;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2DARRAY;v.Texture2DArray.MipLevels=v.Texture2DArray.ArraySize=1;ck(h.dev->CreateShaderResourceView(t.Get(),&v,&view),"D2 texture view");if(uav){D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=format;u.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2DARRAY;u.Texture2DArray.ArraySize=1;ck(h.dev->CreateUnorderedAccessView(t.Get(),&u,uav->ReleaseAndGetAddressOf()),"D2 output view");}
 if(linear){
  v.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
  ck(h.dev->CreateShaderResourceView(t.Get(),&v,linear->ReleaseAndGetAddressOf()),"D2 linear-light view");
 }
}
void postWarpResources(Host& h,Slot& slot,UINT w,UINT height){
 if(!h.sharpenWarp)ck(h.dev->CreateComputeShader(g_d2_sharpenWarp,sizeof(g_d2_sharpenWarp),nullptr,&h.sharpenWarp),"Post-warp RCAS shader");
 if(slot.postWarpW==w&&slot.postWarpH==height)return;
 for(int i=0;i<2;++i)
  texture(h,w,height,DXGI_FORMAT_R16G16B16A16_FLOAT,slot.postWarp[i],slot.postWarpView[i],&slot.postWarpUav[i]);
 slot.postWarpW=w;slot.postWarpH=height;
}
void resources(Host& h,Slot& s,const VbDlssDesc& d,const d2::Carrier& c){
 s.w=c.cw;s.h=c.ch;s.ow=d.outW;s.oh=d.outH;
 texture(h,s.w,s.h,DXGI_FORMAT_R8G8B8A8_UNORM,s.color,s.colorView,&s.colorUav);s.colorVersion++;s.cleanValid=false;float flow[4]={0,0,1,1};texture(h,1,1,DXGI_FORMAT_R32G32B32A32_FLOAT,s.flow,s.flowView,nullptr,flow,16);
 s.floatOutput=h.floatOutput;
 if(s.floatOutput){
  s.resultLinearView.Reset();
  texture(h,s.ow,s.oh,DXGI_FORMAT_R16G16B16A16_FLOAT,s.result,s.resultView,&s.resultUav);
 }else texture(h,s.ow,s.oh,DXGI_FORMAT_R8G8B8A8_UNORM,s.result,s.resultView,&s.resultUav,nullptr,0,&s.resultLinearView);
 uint32_t ctrl[4]={0,1,0,0};D3D11_BUFFER_DESC b{};b.ByteWidth=16;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_SHADER_RESOURCE;b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;D3D11_SUBRESOURCE_DATA init{ctrl,0,0};ck(h.dev->CreateBuffer(&b,&init,&s.ctrl),"D2 control buffer");D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_R32_TYPELESS;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFEREX;v.BufferEx.NumElements=4;v.BufferEx.Flags=D3D11_BUFFEREX_SRV_FLAG_RAW;ck(h.dev->CreateShaderResourceView(s.ctrl.Get(),&v,&s.ctrlView),"D2 control view");
}
bool offline(){
 static const bool v=[]{wchar_t exe[MAX_PATH]{};GetModuleFileNameW(nullptr,exe,MAX_PATH);auto name=std::filesystem::path(exe).filename().wstring();return _wcsicmp(name.c_str(),L"dlssflow3_replay.exe")==0;}();
 return v;
}
// Image-quality Step 6 depth oracle (offline only): the replay hands the bridge each frame's full-resolution truth depth
// (linear eye metres, row 0 at the top) for the frame with this destination time; nonzero when it has one. step is the
// decoded grid's depth step, for the test's identity control.
using D2DepthOracle=int(*)(float time,float* depth,int width,int height,int step);
D2DepthOracle depthOracle=nullptr;
// D2_DEPTH_ORACLE_USE: 0 both consumers (default), 1 "mv" (DLSS's motion vectors only), 2 "warp" (the warp's reprojection only).
int oracleUse(){wchar_t v[8]{};if(!GetEnvironmentVariableW(L"D2_DEPTH_ORACLE_USE",v,8))return 0;return _wcsicmp(v,L"mv")==0?1:_wcsicmp(v,L"warp")==0?2:0;}
#include "d2_record_ops.h"
#include "d2_gpu_entry.h"
}
extern "C" __declspec(dllexport) int d2_test_depth_oracle(D2DepthOracle oracle){if(!offline())return -1;depthOracle=oracle;return 0;}
extern "C" __declspec(dllexport) int d2_eval(const VbDlssDesc* desc,char* msg,int size){
 if(!desc||desc->size!=sizeof(VbDlssDesc)||!desc->device||!desc->source||!desc->proxy)return -1;
 std::lock_guard<std::mutex> guard(mutex);const auto& d=*desc;int selected=offline()?replayMode:mode();auto& s=slots[{d.device,d.key}];Host* hp=nullptr;
 // Offline replays join the shared memory only under a test's own name (never a live session's).
 {static const bool allowed=!offline()||GetEnvironmentVariableW(L"D2J_SHARED_NAME",nullptr,0)!=0;link.allowed=allowed;link.call(d2jQpcSeconds(),s.eye);}
 auto processStart=Steady::now();
 try{
  auto& h=host(d.device);hp=&h;
  return gpuEvaluate(h,s,d,selected,msg,size);
 }catch(const std::exception& e){
  if(s.active){vb_release(d.device,d.key);s.active=false;}s.havePacket=false;
  s.rejectionLatched=true;s.rejection=e.what();s.processMs=milliseconds(processStart);
  std::string text="DLSS paused; Original preserved: "+s.rejection;
  if(msg&&size>0)snprintf(msg,size,"%s",text.c_str());status(text.c_str(),-1,selected,false,&s);
  try{if(hp)raw(*hp,d);}catch(...){return -1;}return 0;
 }
}
extern "C" __declspec(dllexport) int d2_replay_mode(int value){if(!offline())return -1;replayMode=value==2?2:0;return 0;}
extern "C" __declspec(dllexport) void d2_release(ID3D11Device* device,uint64_t key){
 std::lock_guard<std::mutex> guard(mutex);vb_release(device,key);
 auto sit=slots.find({device,key});
 if(sit!=slots.end()){
  auto hit=hosts.find(device);
  if(hit!=hosts.end()){
   for(int e=0;e<2;e++)if(hit->second.eyeSlot[e]==&sit->second)hit->second.eyeSlot[e]=nullptr;
   if(hit->second.evidence)hit->second.evidence->eraseStream(&sit->second);
  }
  slots.erase(sit);
 }
 bool used=false;for(auto& item:slots)if(item.first.first==device)used=true;if(!used)hosts.erase(device);
}
extern "C" __declspec(dllexport) int d2_present_stats(ID3D11Device* device,uint64_t key,D2PresentStats* out){
 if(!offline()||!out||(out->size!=sizeof(D2PresentStats)&&out->size!=D2_PRESENT_STATS_V1_SIZE))return -1;
 std::lock_guard<std::mutex> guard(mutex);auto found=slots.find({device,key});if(found==slots.end())return -1;const auto& s=found->second;
 const uint32_t size=out->size;
 D2PresentStats full{sizeof(D2PresentStats),s.presented,s.fallback,s.ngxCount,s.depthPresented,s.filledPresented,s.overlayFrames,s.overlayPixels,0,s.presetUsed,s.dlssOutW,s.dlssOutH,s.tickSamples?s.tickGpuSum/double(s.tickSamples):0.,s.decoderGpuMs,s.newFrames,0};
 full.size=size;memcpy(out,&full,size);return 0;
}
