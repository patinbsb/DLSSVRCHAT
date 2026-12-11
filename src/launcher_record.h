#pragma once
// Record button: a 60 fps H.264 video (10, 15, 20 or 30 Mbps, MP4) of what DLSSFLOW3 shows, without the pose jitter, with a
// stats HUD in the top-left corner (fps, DLSS, model, upscale, DLSS 5, a frame-time graph) and the active debug view with
// its colour key in the top-right corner. For sharing clips (Twitter and the like take 60 fps H.264 MP4).
//
// Pictures: in DLSS mode the bridge writes the left eye's jitter-free picture, already scaled to the video size, into
// shared memory (src/record_shared.h, src/d2_record.h). When that ring has nothing new for 0.3 s (Original mode, or
// DLSS not presenting), SteamVR's mirror texture of the left eye is used instead, shrunk on the GPU (d2_record.hlsl
// shrink2D). In Original mode the driver does not jitter, so the mirror is still.
//
// Timing: a frame is written every 1/60 s of wall time with the newest picture (repeating it while VRChat has no new
// one), so the video plays at real speed and shows VRChat's own frame rate. Encoding: Media Foundation's sink writer
// (Windows' own H.264 encoder, NVENC through its hardware transform when available); nothing to ship.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <strmif.h>
#include <initguid.h>
#include <codecapi.h>
#include <timeapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "openvr.h"
#include "record_shared.h"
#include "d2r_shrink2D.h"
namespace rec {
constexpr int kFps=60;
constexpr UINT32 kBitrate=10'000'000;
constexpr int kBitrates[4]={10,15,20,30}; // (Mbps, the launcher's choice; 2026-12-01)
inline double qpc(){LARGE_INTEGER f,c;QueryPerformanceFrequency(&f);QueryPerformanceCounter(&c);return double(c.QuadPart)/double(f.QuadPart);}
// %USERPROFILE%\Videos\DLSSFLOW3 (created).
inline std::wstring folder(){
 PWSTR videos=nullptr;std::wstring out;
 if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos,KF_FLAG_CREATE,nullptr,&videos))&&videos)out=videos;
 if(videos)CoTaskMemFree(videos);
 if(out.empty()){wchar_t p[MAX_PATH];if(SUCCEEDED(SHGetFolderPathW(nullptr,CSIDL_PROFILE,nullptr,SHGFP_TYPE_CURRENT,p)))out=std::wstring(p)+L"\\Videos";}
 out+=L"\\DLSSVRCHAT";std::error_code e;std::filesystem::create_directories(out,e);return out;
}
// The H.264 file. Pictures are BGRA rows, top row first; the writer takes RGB32 bottom-up (Media Foundation's default).
class Encoder {
 Microsoft::WRL::ComPtr<IMFSinkWriter> writer;DWORD stream=0;UINT w=0,h=0;LONGLONG index=0;
public:
 HRESULT open(const std::wstring& path,UINT width,UINT height,int fps=kFps,UINT32 bitrate=kBitrate){
  w=width;h=height;index=0;
  Microsoft::WRL::ComPtr<IMFAttributes> attributes;HRESULT hr=MFCreateAttributes(&attributes,2);if(FAILED(hr))return hr;
  attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,TRUE);
  if(FAILED(hr=MFCreateSinkWriterFromURL(path.c_str(),nullptr,attributes.Get(),&writer)))return hr;
  Microsoft::WRL::ComPtr<IMFMediaType> out,in;
  if(FAILED(hr=MFCreateMediaType(&out)))return hr;
  out->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);out->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_H264);out->SetUINT32(MF_MT_AVG_BITRATE,bitrate);
  out->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);out->SetUINT32(MF_MT_MPEG2_PROFILE,eAVEncH264VProfile_High);
  MFSetAttributeSize(out.Get(),MF_MT_FRAME_SIZE,w,h);MFSetAttributeRatio(out.Get(),MF_MT_FRAME_RATE,fps,1);MFSetAttributeRatio(out.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
  if(FAILED(hr=writer->AddStream(out.Get(),&stream)))return hr;
  if(FAILED(hr=MFCreateMediaType(&in)))return hr;
  in->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);in->SetGUID(MF_MT_SUBTYPE,MFVideoFormat_RGB32);in->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive);
  MFSetAttributeSize(in.Get(),MF_MT_FRAME_SIZE,w,h);MFSetAttributeRatio(in.Get(),MF_MT_FRAME_RATE,fps,1);MFSetAttributeRatio(in.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1);
  if(FAILED(hr=writer->SetInputMediaType(stream,in.Get(),nullptr)))return hr;
  // Rate control and a keyframe every 2 s (best effort: not every encoder takes these).
  Microsoft::WRL::ComPtr<ICodecAPI> codec;
  if(SUCCEEDED(writer->GetServiceForStream(stream,GUID_NULL,IID_PPV_ARGS(&codec)))&&codec){
   VARIANT v;VariantInit(&v);v.vt=VT_UI4;v.ulVal=eAVEncCommonRateControlMode_PeakConstrainedVBR;codec->SetValue(&CODECAPI_AVEncCommonRateControlMode,&v);
   v.ulVal=bitrate;codec->SetValue(&CODECAPI_AVEncCommonMeanBitRate,&v);
   v.ulVal=bitrate+bitrate/5;codec->SetValue(&CODECAPI_AVEncCommonMaxBitRate,&v);
   v.ulVal=UINT32(fps*2);codec->SetValue(&CODECAPI_AVEncMPVGOPSize,&v);
  }
  return writer->BeginWriting();
 }
 HRESULT write(const uint8_t* bgra,int fps=kFps){
  if(!writer)return E_UNEXPECTED;
  Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;const DWORD bytes=DWORD(w)*h*4;HRESULT hr=MFCreateMemoryBuffer(bytes,&buffer);if(FAILED(hr))return hr;
  BYTE* data=nullptr;if(FAILED(hr=buffer->Lock(&data,nullptr,nullptr)))return hr;
  for(UINT y=0;y<h;y++)memcpy(data+size_t(h-1-y)*w*4,bgra+size_t(y)*w*4,size_t(w)*4);
  buffer->Unlock();buffer->SetCurrentLength(bytes);
  Microsoft::WRL::ComPtr<IMFSample> sample;if(FAILED(hr=MFCreateSample(&sample)))return hr;sample->AddBuffer(buffer.Get());
  const LONGLONG start=index*10'000'000LL/fps,end=(index+1)*10'000'000LL/fps;
  sample->SetSampleTime(start);sample->SetSampleDuration(end-start);index++;
  return writer->WriteSample(stream,sample.Get());
 }
 HRESULT close(){if(!writer)return S_OK;HRESULT hr=writer->Finalize();writer.Reset();return hr;}
 LONGLONG frames()const{return index;}
};
// What the launcher knows for the HUD (2026-12-01): the settings lines, the debug view and its key, and SteamVR's frame times
// as the fallback when the bridge does not report frames (DLSS off).
struct HudInfo {
 std::vector<std::wstring> lines;                       // after the fps line: DLSS, model, upscale, DLSS 5
 std::wstring debugTitle;                               // empty: no debug view
 std::vector<std::pair<COLORREF,std::wstring>> key;     // its colour key
 double hz=0;                                           // the headset's refresh rate
 std::vector<double> fallbackFrames;                    // SteamVR's frame times (seconds, any origin), oldest first
};
// One video frame's HUD: the fps line and the frame times (ms, oldest first) the recorder measured, plus HudInfo.
struct HudFrame {std::wstring fps;std::vector<double> intervals;const HudInfo* info=nullptr;};
// The HUD, drawn with GDI into the picture: text white with a dark outline over a darkened panel, top left; the frame-time
// graph under it; the debug view's name and colour key top right.
class Hud {
 HDC dc=nullptr;HBITMAP bitmap=nullptr,old=nullptr;HFONT font=nullptr,oldFont=nullptr;uint8_t* bits=nullptr;UINT w=0,h=0;
 void darken(int x0,int y0,int x1,int y1){x0=std::max(x0,0);y0=std::max(y0,0);x1=std::min(x1,int(w));y1=std::min(y1,int(h));
  for(int y=y0;y<y1;y++){uint8_t* p=bits+(size_t(y)*w+x0)*4;for(int x=x0;x<x1;x++,p+=4){p[0]=uint8_t(p[0]*2/5);p[1]=uint8_t(p[1]*2/5);p[2]=uint8_t(p[2]*2/5);}}}
 void fill(int x0,int y0,int x1,int y1,COLORREF c){RECT r{x0,y0,x1,y1};HBRUSH b=CreateSolidBrush(c);FillRect(dc,&r,b);DeleteObject(b);}
 void text(int x,int y,const std::wstring& t,COLORREF c=RGB(255,255,255)){
  SetTextColor(dc,RGB(0,0,0));for(int dy=-2;dy<=2;dy++)for(int dx=-2;dx<=2;dx++)if(dx||dy)TextOutW(dc,x+dx,y+dy,t.c_str(),int(t.size()));
  SetTextColor(dc,c);TextOutW(dc,x,y,t.c_str(),int(t.size()));}
 int width(const std::wstring& t){SIZE s{};GetTextExtentPoint32W(dc,t.c_str(),int(t.size()),&s);return s.cx;}
public:
 uint8_t* pixels(){return bits;}
 bool init(UINT width,UINT height){
  w=width;h=height;dc=CreateCompatibleDC(nullptr);if(!dc)return false;
  BITMAPINFO info{};info.bmiHeader.biSize=sizeof(info.bmiHeader);info.bmiHeader.biWidth=LONG(w);info.bmiHeader.biHeight=-LONG(h);info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
  void* p=nullptr;bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&p,nullptr,0);if(!bitmap||!p)return false;bits=static_cast<uint8_t*>(p);old=HBITMAP(SelectObject(dc,bitmap));
  const int size=std::max(14,int(std::lround(h*.024)));
  font=CreateFontW(-size,0,0,0,FW_BOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,FIXED_PITCH|FF_MODERN,L"Consolas");
  oldFont=HFONT(SelectObject(dc,font));SetBkMode(dc,TRANSPARENT);return true;
 }
 void draw(const HudFrame& f){
  if(!dc||!f.info)return;GdiFlush();const HudInfo& in=*f.info;
  TEXTMETRICW tm{};GetTextMetricsW(dc,&tm);const int step=tm.tmHeight+tm.tmHeight/6,m=std::max(8,int(w/60));
  std::vector<std::wstring> lines;lines.push_back(f.fps);lines.insert(lines.end(),in.lines.begin(),in.lines.end());
  // Top left: the lines, then the graph.
  int textW=0;for(auto& l:lines)textW=std::max(textW,width(l));
  const int gw=std::max(textW,int(w*.26)),gh=std::max(40,int(h*.10)),gy=m+int(lines.size())*step+step/3;
  darken(m-6,m-4,m+gw+6,gy+gh+step+6);
  for(size_t n=0;n<lines.size();n++)text(m,m+int(n)*step,lines[n]);
  {const double period=in.hz>20?1000./in.hz:1000./90,top=std::max(4*period,40.);
   fill(m,gy,m+gw,gy+gh,RGB(20,20,20));
   for(int k=1;k<=3;k++){const int y=gy+gh-int(gh*std::min(k*period,top)/top);fill(m,y,m+gw,y+1,k==1?RGB(110,110,110):RGB(70,70,70));}
   const size_t n=f.intervals.size();const int bars=std::min<int>(int(n),std::max(1,gw/3));
   for(int b=0;b<bars;b++){const double ms=f.intervals[n-bars+b];const int bh=std::max(1,int(gh*std::min(ms,top)/top));
    const COLORREF c=ms<=1.5*period?RGB(60,220,90):(ms<=2.5*period?RGB(240,200,40):RGB(240,60,50));
    const int x0=m+int(int64_t(b)*gw/bars),x1=std::max(x0+1,m+int(int64_t(b+1)*gw/bars)-1);fill(x0,gy+gh-bh,x1,gy+gh,c);}
   wchar_t t[96];swprintf(t,96,L"frame time (ms), line %.1f = %.0f Hz",period,1000./period);text(m,gy+gh+2,t,RGB(200,200,200));}
  // Top right: the debug view and its key.
  if(!in.debugTitle.empty()){
   const int sq=tm.tmHeight*3/4;int boxW=width(in.debugTitle);for(auto& k:in.key)boxW=std::max(boxW,sq+int(tm.tmAveCharWidth)+width(k.second));
   const int x=int(w)-m-boxW,rows=1+int(in.key.size());darken(x-6,m-4,int(w)-m+6,m+rows*step+4);
   text(x,m,in.debugTitle);
   for(size_t k=0;k<in.key.size();k++){const int y=m+int(k+1)*step;fill(x,y+(tm.tmHeight-sq)/2,x+sq,y+(tm.tmHeight-sq)/2+sq,in.key[k].first);text(x+sq+tm.tmAveCharWidth,y,in.key[k].second);}
  }
  GdiFlush();
 }
 ~Hud(){if(dc){if(oldFont)SelectObject(dc,oldFont);if(old)SelectObject(dc,old);DeleteDC(dc);}if(bitmap)DeleteObject(bitmap);if(font)DeleteObject(font);}
};
// SteamVR's mirror of the left eye, shrunk to the video size on the GPU and read back (the fallback source).
class Mirror {
 Microsoft::WRL::ComPtr<ID3D11Device> dev;Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;ID3D11ShaderResourceView* view=nullptr;
 Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;Microsoft::WRL::ComPtr<ID3D11Buffer> constants;Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
 Microsoft::WRL::ComPtr<ID3D11Texture2D> target,stage;Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;UINT w=0,h=0;bool srgb=false;double triedAt=-1e9;
 struct Cb{UINT out[4];float src[4];UINT flags[4];};
 void release(){if(view&&vr::VRCompositor())vr::VRCompositor()->ReleaseMirrorTextureD3D11(view);view=nullptr;}
 bool open(){
  if(view)return true;double now=qpc();if(now-triedAt<1)return false;triedAt=now;
  if(!vr::VRSystem()||!vr::VRCompositor())return false;
  if(!dev){
   int32_t adapterIndex=0;vr::VRSystem()->GetDXGIOutputInfo(&adapterIndex);Microsoft::WRL::ComPtr<IDXGIFactory1> factory;if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))return false;
   Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;if(FAILED(factory->EnumAdapters1(adapterIndex<0?0:adapterIndex,&adapter)))return false;
   D3D_FEATURE_LEVEL level;if(FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,&level,&ctx)))return false;
   if(FAILED(dev->CreateComputeShader(g_d2r_shrink2D,sizeof(g_d2r_shrink2D),nullptr,&shader)))return false;
   D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(Cb);b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(dev->CreateBuffer(&b,nullptr,&constants)))return false;
   D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.MaxLOD=D3D11_FLOAT32_MAX;if(FAILED(dev->CreateSamplerState(&s,&sampler)))return false;
  }
  if(vr::VRCompositor()->GetMirrorTextureD3D11(vr::Eye_Left,dev.Get(),reinterpret_cast<void**>(&view))!=vr::VRCompositorError_None||!view){view=nullptr;return false;}
  D3D11_SHADER_RESOURCE_VIEW_DESC vd;view->GetDesc(&vd);
  if(vd.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D){release();return false;}
  srgb=vd.Format==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB||vd.Format==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
  return true;
 }
public:
 // The mirror's size (0 when unavailable).
 bool size(UINT& width,UINT& height){
  if(!open())return false;Microsoft::WRL::ComPtr<ID3D11Resource> r;view->GetResource(&r);Microsoft::WRL::ComPtr<ID3D11Texture2D> t;if(FAILED(r.As(&t)))return false;
  D3D11_TEXTURE2D_DESC d;t->GetDesc(&d);width=d.Width;height=d.Height;return width>0&&height>0;
 }
 // One picture at width x height into out (BGRA, top row first).
 bool read(UINT width,UINT height,std::vector<uint8_t>& out){
  UINT mw=0,mh=0;if(!size(mw,mh))return false;
  if(w!=width||h!=height||!target){
   w=width;h=height;D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
   if(FAILED(dev->CreateTexture2D(&d,nullptr,target.ReleaseAndGetAddressOf())))return false;
   if(FAILED(dev->CreateUnorderedAccessView(target.Get(),nullptr,uav.ReleaseAndGetAddressOf())))return false;
   d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;if(FAILED(dev->CreateTexture2D(&d,nullptr,stage.ReleaseAndGetAddressOf())))return false;
  }
  Cb cb{{w,h,0,0},{0,0,float(mw),float(mh)},{0,srgb?1u:0u,0,0}};ctx->UpdateSubresource(constants.Get(),0,nullptr,&cb,0,0);
  ID3D11ShaderResourceView* views[2]={nullptr,view};ctx->CSSetShaderResources(0,2,views);auto c=constants.Get();ctx->CSSetConstantBuffers(0,1,&c);auto s=sampler.Get();ctx->CSSetSamplers(0,1,&s);
  auto u=uav.Get();ctx->CSSetUnorderedAccessViews(0,1,&u,nullptr);ctx->CSSetShader(shader.Get(),nullptr,0);ctx->Dispatch((w+7)/8,(h+7)/8,1);
  ID3D11UnorderedAccessView* noUav=nullptr;ctx->CSSetUnorderedAccessViews(0,1,&noUav,nullptr);ID3D11ShaderResourceView* noViews[2]{};ctx->CSSetShaderResources(0,2,noViews);
  ctx->CopyResource(stage.Get(),target.Get());
  D3D11_MAPPED_SUBRESOURCE m{};if(FAILED(ctx->Map(stage.Get(),0,D3D11_MAP_READ,0,&m)))return false;
  out.resize(size_t(w)*h*4);for(UINT y=0;y<h;y++)memcpy(out.data()+size_t(y)*w*4,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,size_t(w)*4);
  ctx->Unmap(stage.Get(),0);return true;
 }
 ~Mirror(){release();}
};
class Recorder {
 std::thread worker;std::atomic<bool> stopFlag{false};bool preferBridge=true;UINT32 bitrate=kBitrate;std::mutex lock;HudInfo hud;std::wstring file,error;
 std::atomic<long long> written{0},bridgePictures{0},mirrorPictures{0};std::atomic<double> started{0};
 // The bridge's newest picture into out when it is newer than `last` and fits; true when out changed.
 static bool ringPicture(D2RShared* ring,UINT w,UINT h,uint64_t& last,std::vector<uint8_t>& out){
  const uint64_t count=ring->written;if(!count||count==last)return false;
  const auto& slot=ring->slot[(count-1)%kD2RSlots];
  for(int tries=0;tries<4;tries++){
   const long seq=slot.seq;if(seq&1){Sleep(0);continue;}MemoryBarrier();
   const UINT sw=slot.width,sh=slot.height;if(!sw||!sh||sw>kD2RMaxW||sh>kD2RMaxH)return false;
   out.resize(size_t(w)*h*4);
   if(sw==w&&sh==h)memcpy(out.data(),slot.pixels,out.size());
   else for(UINT y=0;y<h;y++){const UINT sy=UINT(uint64_t(y)*sh/h);for(UINT x=0;x<w;x++){const UINT sx=UINT(uint64_t(x)*sw/w);memcpy(&out[(size_t(y)*w+x)*4],&slot.pixels[(size_t(sy)*sw+sx)*4],4);}} // (the bridge changed size)
   MemoryBarrier();
   if(slot.seq==seq){last=count;return true;}
  }
  return false;
 }
 void run(){
  HRESULT co=CoInitializeEx(nullptr,COINIT_MULTITHREADED);const bool mf=SUCCEEDED(MFStartup(MF_VERSION));timeBeginPeriod(1);
  HANDLE map=nullptr;D2RShared* ring=d2rOpen(map);Mirror mirror;Encoder encoder;Hud overlay;
  std::vector<uint8_t> picture;UINT w=0,h=0;uint64_t lastRing=0;double lastRingAt=-1e9;
  try{
   if(!mf)throw std::wstring(L"Media Foundation is unavailable.");
   // The video size: the bridge's picture when it is writing, else the mirror's aspect at 1080 rows.
   const double waitUntil=qpc()+3;
   while(!stopFlag&&qpc()<waitUntil){
    if(ring&&ring->written&&qpc()-ring->heartbeatQpc<.3){
     const auto& s=ring->slot[(ring->written-1)%kD2RSlots];
     const long seq=s.seq;
     if(!(seq&1)){
      MemoryBarrier();const UINT sw=s.width,sh=s.height;MemoryBarrier();
      if(s.seq==seq&&sw>0&&sh>0&&sw<=kD2RMaxW&&sh<=kD2RMaxH){w=sw;h=sh;break;}
     }
    }
    UINT mw=0,mh=0;if(mirror.size(mw,mh)){h=1080;w=UINT(std::lround(double(mw)*h/mh))&~3u;if(qpc()>waitUntil-(preferBridge?1:2.5))break;}
    Sleep(20);
   }
   if(!w||!h)throw std::wstring(L"No picture: neither the bridge nor SteamVR's mirror is available (is SteamVR running?).");
   if(!overlay.init(w,h))throw std::wstring(L"Could not create the HUD bitmap.");
   picture.assign(size_t(w)*h*4,0);
   HRESULT hr=encoder.open(file,w,h,kFps,bitrate);if(FAILED(hr)){wchar_t t[160];swprintf(t,160,L"Could not start the H.264 encoder (0x%08lx).",(unsigned long)hr);throw std::wstring(t);}
   const double t0=qpc();started=t0;long long n=0;
   while(!stopFlag){
    const double due=t0+double(n)/kFps;double now=qpc();
    if(now<due){double wait=due-now;if(wait>.002)Sleep(DWORD((wait-.0015)*1000));continue;}
    if(ring&&ringPicture(ring,w,h,lastRing,picture)){lastRingAt=now;bridgePictures++;}
    else if(now-lastRingAt>.3&&mirror.read(w,h,picture))mirrorPictures++;
    memcpy(overlay.pixels(),picture.data(),picture.size());
    {HudInfo info;{std::lock_guard<std::mutex> g(lock);info=hud;}HudFrame frame;frame.info=&info;
     // (2026-12-01) The frame times: the bridge's arrival time of every new VRChat frame (DLSS mode), else SteamVR's.
     std::vector<double> times;
     if(ring&&ring->vrFrames>1&&now-ring->heartbeatQpc<.5){const uint64_t count=ring->vrFrames;const uint64_t k0=count>kD2RFrameRing-8?count-(kD2RFrameRing-8):0;
      for(uint64_t k=k0;k<count;k++){const double t=ring->vrFrameQpc[k%kD2RFrameRing];if(t>now-4&&t<=now+.1)times.push_back(t);}
      if(!times.empty()&&now-times.back()>.5)times.clear();}
     const bool fromBridge=!times.empty();
     if(!fromBridge)times=info.fallbackFrames;
     std::sort(times.begin(),times.end());
     for(size_t k=1;k<times.size();k++)frame.intervals.push_back((times[k]-times[k-1])*1000);
     double fpsNow=0;{const double last=fromBridge?now:(times.empty()?0:times.back());size_t a=times.size();while(a>0&&times[a-1]>last-1.0)a--;
      if(times.size()-a>=2)fpsNow=double(times.size()-a-1)/(times.back()-times[a]);}
     wchar_t t[120];
     if(fpsNow>0){double worst=0,sum=0;size_t k=frame.intervals.size(),used=0;for(size_t q=k>120?k-120:0;q<k;q++){worst=std::max(worst,frame.intervals[q]);sum+=frame.intervals[q];used++;}
      swprintf(t,120,L"FPS %.1f  (%.1f ms avg, worst %.1f)",fpsNow,used?sum/used:0.,worst);}
     else swprintf(t,120,L"FPS --");
     frame.fps=t;overlay.draw(frame);}
    hr=encoder.write(overlay.pixels());if(FAILED(hr)){wchar_t t[160];swprintf(t,160,L"Encoding failed (0x%08lx).",(unsigned long)hr);throw std::wstring(t);}
    n++;written=n;
   }
  }catch(const std::wstring& e){std::lock_guard<std::mutex> g(lock);error=e;}
  HRESULT closed=encoder.close();if(FAILED(closed)){std::lock_guard<std::mutex> g(lock);if(error.empty()){wchar_t t[160];swprintf(t,160,L"Could not finish the video file (0x%08lx).",(unsigned long)closed);error=t;}}
  d2rClose(map,ring);timeEndPeriod(1);if(mf)MFShutdown();if(SUCCEEDED(co))CoUninitialize();
 }
public:
 bool running()const{return worker.joinable();}
 // Starts a new file in the videos folder; returns its path.
 // dlss: DLSS mode is on, so wait up to 2 s for the bridge's pictures (it reads control.ini twice a second).
 std::wstring start(bool dlss,int mbps=10){
  if(running())return file;preferBridge=dlss;bitrate=UINT32(std::clamp(mbps,1,100))*1'000'000u;
  wchar_t name[64];std::time_t t=std::time(nullptr);std::tm local{};localtime_s(&local,&t);wcsftime(name,64,L"dlssflow3-%Y%m%d-%H%M%S.mp4",&local);
  file=folder()+L"\\"+name;{std::lock_guard<std::mutex> g(lock);error.clear();}written=0;bridgePictures=0;mirrorPictures=0;started=0;stopFlag=false;
  worker=std::thread([this]{run();});return file;
 }
 void stop(){stopFlag=true;if(worker.joinable())worker.join();}
 void setHud(HudInfo info){std::lock_guard<std::mutex> g(lock);hud=std::move(info);}
 std::wstring path()const{return file;}
 std::wstring failure(){std::lock_guard<std::mutex> g(lock);return error;}
 // "Recording 0:12, 720 frames (bridge 610 pictures, mirror 0)".
 std::wstring summary(){
  const long long n=written;const int seconds=int(n/kFps);wchar_t t[200];
  swprintf(t,200,L"%ls %d:%02d, %lld frames (jitter-free bridge pictures %lld, mirror pictures %lld)",running()&&!stopFlag?L"Recording":L"Recorded",seconds/60,seconds%60,n,bridgePictures.load(),mirrorPictures.load());
  return t;
 }
 ~Recorder(){stop();}
};
}
