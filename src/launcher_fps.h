// The launcher's (src/main.cpp) FPS lever and its measurement.
//  - ForkChannel: the vrupscale fork's shared-memory control channel inside vrcompositor.exe
//    (fork/src/control_shared.h). Sets the proxy factor (output = eye x factor) and tells the fork
//    that the game's render size is changing.
//  - ResolutionControl: while VRChat runs in DLSS mode, SteamVR's global resolution is lowered so
//    VRChat's eye picture is 1/ratio of the headset's (src/resolution.h). SteamVR
//    applies its global value to a running game at once; the per-application value only when the
//    game starts (archive/DLSS FLOW RESEARCH/vrupscale_dlss/app/gameres.h). The user's value is stored in
//    control.ini before the first change and put back on Original, VRChat closing, the launcher
//    closing, at the next start after a crash, and by setup.ps1 -Action Revert/RestoreResolution.
//  - FrameTimer: SteamVR's per-frame GPU timings (IVRCompositor::GetFrameTimings): VRChat's GPU
//    time and the compositor's (which includes the bridge and NGX).
//  - Benchmark: native (avatar off, Original, full resolution) against DLSS (avatar on, lowered
//    resolution), twice each, with a JSON report and the plan's 25% success bar. GPU cost per VRChat frame from
//    Windows' GPU time per process (VRChat and the compositor, which hosts the bridge; schema 4), and VRChat's frame
//    rate in each half.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#include "openvr.h"
#include "resolution.h"
#include "gpu_process_time.h"
#include "../fork/src/control_shared.h"
namespace fps {
inline bool seqRead(volatile int32_t* seq,void* dst,const void* src,size_t n){
 for(int tries=0;tries<256;tries++){int32_t a=*seq;if(a&1){YieldProcessor();continue;}MemoryBarrier();memcpy(dst,src,n);MemoryBarrier();if(*seq==a)return true;}return false;
}
inline void seqWrite(volatile int32_t* seq,void* dst,const void* src,size_t n){InterlockedIncrement((volatile LONG*)seq);MemoryBarrier();memcpy(dst,src,n);MemoryBarrier();InterlockedIncrement((volatile LONG*)seq);}
struct ForkChannel {
 HANDLE map=nullptr;VuShared* sh=nullptr;
 bool open(){
  if(sh)return true;map=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,VU_CONTROL_NAME);if(!map)return false;
  sh=static_cast<VuShared*>(MapViewOfFile(map,FILE_MAP_ALL_ACCESS,0,0,0));
  if(!sh||sh->magic!=kVuMagic||sh->layout!=kVuLayout||sh->size!=sizeof(VuShared)){close();return false;}return true;
 }
 void close(){if(sh)UnmapViewOfFile(sh);if(map)CloseHandle(map);sh=nullptr;map=nullptr;}
 ~ForkChannel(){close();}
 // The fork publishes about four times a second; older than two seconds means SteamVR is gone.
 bool status(VuStatus& out){if(!open())return false;if(!seqRead(&sh->statusSeq,&out,&sh->status,sizeof(out))){return false;}if(GetTickCount()-out.tick>2000){close();return false;}return true;}
 bool factor(float f){
  VuStatus st;if(!status(st))return false;f=std::round(std::clamp(f,1.f,3.f)*100)/100;
  if(std::abs(st.current.upscaleFactor-f)<.005f)return true;VuSettings s=st.current;s.upscaleFactor=f;seqWrite(&sh->settingsSeq,&sh->settings,&s,sizeof(s));return true;
 }
 float currentFactor(){VuStatus st;return status(st)?st.current.upscaleFactor:0.f;}
 void command(uint32_t c){if(!open())return;sh->command=c;MemoryBarrier();InterlockedIncrement((volatile LONG*)&sh->commandSeq);}
};
// control.ini keys (section DLSSFLOW3): resolutionLowered 0/1, resolutionBase (the user's
// supersampleScale), resolutionBaseManual 0/1 (Custom or Auto).
struct ResolutionControl {
 std::wstring ini;bool lowered=false;float baseScale=1;bool baseManual=false;double fraction=1;int nativeW=0,nativeH=0,observedW=0,observedH=0;
 int panelW=d2res::kNativeW,panelH=d2res::kNativeH;
 ULONGLONG changedAt=0;float proxyFactor=1;int hintW=-1,hintH=-1;std::wstring note=L"VRChat resolution unchanged.";bool recoveryPending=false;
 d2res::Lever lever;d2res::Lever::Act lastAct=d2res::Lever::None;
 // What the lever log adds (headset session 2): the stream the lever was fed (main.cpp sets these before tick) and whether
 // the launcher is sending DLSSFLOW3Enabled (lastEnabledAt: GetTickCount64 of the last send, 0 = never).
 int statusAgeMs=-1;double carrierFrac=-1;ULONGLONG lastEnabledAt=0,lastLogAt=0;
 // The suite (src/launcher_suite.h) sets a fixed fraction itself: tick then only records what the bridge sees.
 bool external=false;
 bool logging=true;
 // Supersampling of the native eye: the fork's proxy factor above 1 (main.cpp sets superFactor each update; 1 = off).
 double superFactor=1;bool superApplied=false;
 // control.ini leverEvent (a counter) and suitePhase (ASCII name or empty): the bridge takes capture windows from them.
 unsigned eventCount=0;
 void event(){eventCount++;WritePrivateProfileStringW(L"DLSSFLOW3",L"leverEvent",std::to_wstring(eventCount).c_str(),ini.c_str());}
 void suitePhase(const std::string& name){std::wstring w(name.begin(),name.end());WritePrivateProfileStringW(L"DLSSFLOW3",L"suitePhase",w.c_str(),ini.c_str());}
 // Every lever step and every change of state, one line each (lever-log.txt beside control.ini): headset session 1
 // had to be reconstructed from the compositor's log.
 void log(d2res::Lever::Act act,const d2res::Target& t,int obsW,int obsH,bool verified){
  if(!logging||ini.empty())return;auto slash=ini.find_last_of(L'\\');std::wstring path=(slash==std::wstring::npos?std::wstring(L"."):ini.substr(0,slash))+L"\\lever-log.txt";
  WIN32_FILE_ATTRIBUTE_DATA info{};if(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info)&&info.nFileSizeLow>(1u<<20))DeleteFileW(path.c_str());
  FILE* f=_wfopen(path.c_str(),L"ab");if(!f)return;SYSTEMTIME st;GetLocalTime(&st);bool enabledSent=lastEnabledAt&&GetTickCount64()-lastEnabledAt<=2500;lastLogAt=GetTickCount64();
  fprintf(f,"%04d-%02d-%02d %02d:%02d:%02d.%03d %ls fraction=%.4f open=%.4f good=%.4f corrections=%d observed=%dx%d verified=%d pictureVerified=%d statusAgeMs=%d carrierFrac=%.3f target=%dx%d hint=%dx%d native=%dx%d enabledSent=%d leverEvent=%u\r\n",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond,st.wMilliseconds,d2res::Lever::name(act),lever.fraction,lever.openFraction,lever.goodFraction,lever.corrections,obsW,obsH,verified?1:0,verified?1:0,statusAgeMs,carrierFrac,t.eyeW,t.eyeH,lever.expectedW(),lever.expectedH(),lever.nativeW,lever.nativeH,enabledSent?1:0,eventCount);fclose(f);
 }
 void load(const std::wstring& path){ini=path;wchar_t text[64];
  lowered=GetPrivateProfileIntW(L"DLSSFLOW3",L"resolutionLowered",0,ini.c_str())!=0;GetPrivateProfileStringW(L"DLSSFLOW3",L"resolutionBase",L"1",text,64,ini.c_str());baseScale=float(_wtof(text));
  baseManual=GetPrivateProfileIntW(L"DLSSFLOW3",L"resolutionBaseManual",0,ini.c_str())!=0;recoveryPending=lowered;eventCount=unsigned(GetPrivateProfileIntW(L"DLSSFLOW3",L"leverEvent",0,ini.c_str()));if(!(baseScale>.05f&&baseScale<10))baseScale=1;}
 void save(){wchar_t text[64];swprintf(text,64,L"%.4f",baseScale);WritePrivateProfileStringW(L"DLSSFLOW3",L"resolutionLowered",lowered?L"1":L"0",ini.c_str());WritePrivateProfileStringW(L"DLSSFLOW3",L"resolutionBase",text,ini.c_str());WritePrivateProfileStringW(L"DLSSFLOW3",L"resolutionBaseManual",baseManual?L"1":L"0",ini.c_str());}
 static bool settings(){return vr::VRSettings()!=nullptr;}
 // Query SteamVR for the headset's 100% panel render size (recommended target divided by sqrt(supersampleScale)).
 void detectPanelSize(vr::IVRSystem* sys,vr::IVRSettings* st){
  if(!sys||lowered)return;
  uint32_t recW=0,recH=0;sys->GetRecommendedRenderTargetSize(&recW,&recH);
  if(recW<100||recH<100)return;
  double ss=1.0;
  if(st){
   vr::EVRSettingsError eb=vr::VRSettingsError_None,ef=vr::VRSettingsError_None;
   bool manual=st->GetBool(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleManualOverride_Bool,&eb);
   if(eb!=vr::VRSettingsError_None||manual){
    float sc=st->GetFloat(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleScale_Float,&ef);
    if(ef==vr::VRSettingsError_None&&sc>.05f&&sc<10.f)ss=double(sc);
   }
  }
  const double lin=std::sqrt(std::max(.05,ss));
  const int pw=int(std::lround(double(recW)/lin/2.0))*2;
  const int ph=int(std::lround(double(recH)/lin/2.0))*2;
  if(pw>=1000&&pw<=6000&&ph>=1000&&ph<=6000){panelW=pw;panelH=ph;}
 }
 // When SteamVR is on "Auto" (baseManual == false), SupersampleScale_Float does not reflect SteamVR's active auto scale
 // (e.g. 150% = 2468x2744 on RTX 3080), while apply() switches SupersampleManualOverride to true (relative to 1.0 = panelW x panelH).
 // Estimating the pre-lowering scale from lever.nativeW x lever.nativeH keeps apply() and lever.expectedW/H consistent on Auto too.
 double effectiveBase()const{
  if(baseManual)return double(baseScale);
  const int nw=lever.nativeW>0?lever.nativeW:nativeW,nh=lever.nativeH>0?lever.nativeH:nativeH;
  if(nw>0&&nh>0)return std::clamp(double(nw)*nh/(double(panelW)*panelH),.2,5.);
  return 1.;
 }
 void apply(double f){
  vr::EVRSettingsError e=vr::VRSettingsError_None;fraction=std::clamp(f,.05,1.);float scale=float(std::clamp(effectiveBase()*fraction,.2,5.));
  vr::VRSettings()->SetBool(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleManualOverride_Bool,true,&e);vr::VRSettings()->SetFloat(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleScale_Float,scale,&e);changedAt=GetTickCount64();event();
 }
 // Put the user's resolution back (through OpenVR; SteamVR saves it).
 bool restore(ForkChannel& fork){
  if(!lowered)return true;if(!settings())return false;vr::EVRSettingsError e=vr::VRSettingsError_None,e2=vr::VRSettingsError_None;
  vr::VRSettings()->SetFloat(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleScale_Float,baseScale,&e);vr::VRSettings()->SetBool(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleManualOverride_Bool,baseManual,&e2);
  if(e!=vr::VRSettingsError_None||e2!=vr::VRSettingsError_None){note=L"Could not restore SteamVR's resolution; run Revert SteamVR with SteamVR closed.";return false;}
  lowered=false;recoveryPending=false;save();hint(0,0);fraction=1;{bool keep=lever.latched;lever.forget();lever.latched=keep;}changedAt=GetTickCount64();fork.factor(1.f);fork.command(kVuCmdResolutionChanging);proxyFactor=1;superApplied=false;event();note=L"SteamVR resolution restored to your own setting.";return true;
 }
 // A fixed pixel fraction chosen by the suite (src/launcher_suite.h), not by the lever: the user's scale is saved before the first
 // change and put back by restore(), exactly as for the lever. hintW/H: the picture the bridge should find (0 = none).
 // The proxy factor follows the expected picture so that the output keeps the headset's density.
 bool applyFixed(double f,int hintW_,int hintH_,ForkChannel& fork){
  if(!settings())return false;VuStatus st;if(!fork.status(st))return false;
  if(!lowered){
   vr::EVRSettingsError e=vr::VRSettingsError_None;baseScale=vr::VRSettings()->GetFloat(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleScale_Float,&e);if(e!=vr::VRSettingsError_None||!(baseScale>.05f&&baseScale<10))baseScale=1;
   baseManual=vr::VRSettings()->GetBool(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleManualOverride_Bool,&e);if(e!=vr::VRSettingsError_None)baseManual=false;
   lowered=true;save();
  }
  hint(hintW_,hintH_);fork.command(kVuCmdResolutionChanging);apply(f);
  int refW=nativeW>0?nativeW:panelW;if(hintW_>0){proxyFactor=float(std::clamp(std::round(100.*refW/hintW_)/100.,1.,3.));fork.factor(proxyFactor);}
  wchar_t text[160];swprintf(text,160,L"Suite: SteamVR pixel fraction %.3f, expecting a %dx%d picture.",fraction,hintW_,hintH_);note=text;return true;
 }
 // Supersampling (native eye): the proxy is enlarged and the compositor samples the bigger picture. The bridge clamps DLSS's output to
 // 4096 px per side (d2_gpu_entry.h), so the factor is limited to 4096 / the larger side of VRChat's texture.
 void super(ForkChannel& fork){
  if(superFactor>1.001){
   double tw=nativeW>0?nativeW:panelW,th=nativeH>0?nativeH:panelH,limit=4096./std::max(tw,th),f=superFactor;bool clamped=false;if(f>limit){f=std::max(1.,limit);clamped=true;}
   if(fork.factor(float(f))){superApplied=true;wchar_t text[240];swprintf(text,240,L"Supersampling x%.2f: VRChat's eye %.0fx%.0f is presented at x%.2f per axis.%ls",f,tw,th,f,clamped?L" Clamped: DLSS's output is limited to 4096 px, so the requested factor was reduced.":L"");note=text;}
  }else if(superApplied){if(fork.factor(1.f))superApplied=false;}
 }
 // The eye size the launcher asked for, for the bridge (control.ini pictureHintWidth/Height): a
 // lowered resolution leaves VRChat's textures at full size and draws into their top-left part,
 // which the bridge has to find (src/picture.h). 0 = no hint.
 void hint(int w,int h){if(w==hintW&&h==hintH)return;hintW=w;hintH=h;wchar_t text[16];swprintf(text,16,L"%d",w);WritePrivateProfileStringW(L"DLSSFLOW3",L"pictureHintWidth",text,ini.c_str());swprintf(text,16,L"%d",h);WritePrivateProfileStringW(L"DLSSFLOW3",L"pictureHintHeight",text,ini.c_str());}
 // One control step (500 ms timer). want: lower now. observed: VRChat's eye (its picture) as the
 // bridge sees it; verified: the bridge decoded a frame at that size (until then the size may be a
 // search candidate or the whole texture, so the closed loop waits: the first headset session's
 // loop read the unchanged texture size and lowered SteamVR's resolution again and again).
 void tick(bool want,int scale,int obsW,int obsH,bool verified,ForkChannel& fork){
  using L=d2res::Lever;observedW=obsW;observedH=obsH;auto now=GetTickCount64();
  if(recoveryPending&&settings()){restore(fork);return;}
  if(external){if(obsW>0&&obsH>0&&!lowered&&now-changedAt>3000){nativeW=obsW;nativeH=obsH;}return;}
  auto t=d2res::targetNative(scale,panelW,panelH);
  if(!want){lever.step(now,false,t,obsW,obsH,verified);if(lowered){restore(fork);log(L::Restore,t,obsW,obsH,verified);lastAct=L::Restore;}else if(obsW>0&&obsH>0&&now-changedAt>3000){nativeW=obsW;nativeH=obsH;}if(!lowered)super(fork);return;}
  if(superApplied)super(fork);
  if(!settings())return;
  VuStatus st;if(!fork.status(st)){note=L"Resolution lever off: the SteamVR fork's control channel is not available (install this package's files).";if(lowered){restore(fork);log(L::Restore,t,obsW,obsH,verified);}return;}
  if(!lowered){
   vr::EVRSettingsError e=vr::VRSettingsError_None;float s=vr::VRSettings()->GetFloat(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleScale_Float,&e);if(e==vr::VRSettingsError_None&&s>.05f&&s<10.f)baseScale=s;
   bool m=vr::VRSettings()->GetBool(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleManualOverride_Bool,&e);if(e==vr::VRSettingsError_None)baseManual=m;
  }
  const double preBase=(!lowered&&obsW>0&&obsH>0&&!baseManual)?std::clamp(double(obsW)*obsH/(double(panelW)*panelH),.2,5.):effectiveBase();
  lever.minFraction=std::max(.05,d2res::kSteamVrMinScale/std::max(.05,preBase)); /* (Block 3: SteamVR's floor, as apply() clamps) */
  auto act=lever.step(now,true,t,obsW,obsH,verified);
  if(act!=lastAct||L::changes(act)||(act!=L::Steady&&act!=L::NotNeeded&&act!=L::None&&now-lastLogAt>=5000))log(act,t,obsW,obsH,verified);lastAct=act;
  switch(act){
  case L::WaitCarrier:note=L"Resolution lever waiting for a verified full-size picture from the avatar (3 s) before it lowers anything. Is the avatar loaded, OSC on, DLSSFLOW3Enabled on?";return;
  case L::WaitSize:note=L"Resolution lever waiting for VRChat's eye size from the bridge.";return;
  case L::NotNeeded:note=L"VRChat's eye is already no larger than the source needs; resolution unchanged.";return;
  case L::Lower:{
   nativeW=obsW;nativeH=obsH;vr::EVRSettingsError e=vr::VRSettingsError_None;baseScale=vr::VRSettings()->GetFloat(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleScale_Float,&e);if(e!=vr::VRSettingsError_None||!(baseScale>.05f&&baseScale<10))baseScale=1;
   baseManual=vr::VRSettings()->GetBool(vr::k_pch_SteamVR_Section,vr::k_pch_SteamVR_SupersampleManualOverride_Bool,&e);if(e!=vr::VRSettingsError_None)baseManual=false;
   lowered=true;save();hint(lever.expectedW(),lever.expectedH());fork.command(kVuCmdResolutionChanging);apply(lever.fraction);note=lever.fraction<=lever.minFraction+1e-9?L"Resolution lowered to SteamVR's minimum (20% of the pixels, about 2.24x; 2.5x and above cannot go lower); waiting for the bridge to find VRChat's picture.":L"Resolution lowered; waiting for the bridge to find VRChat's picture.";return;}
  case L::Correct:case L::Fallback:case L::Nudge:
   hint(lever.expectedW(),lever.expectedH());fork.command(kVuCmdResolutionChanging);apply(lever.fraction);
   note=act==L::Nudge?L"The bridge did not find VRChat's lowered picture: trying one pixel wider (the avatar writes nothing at an odd width).":act==L::Correct?L"Resolution corrected towards the target; waiting for the bridge to find VRChat's picture.":L"The bridge did not find VRChat's picture after the last step: back to the last resolution it was found at.";return;
  case L::Release:
   restore(fork);note=L"Resolution lever released: the bridge did not find VRChat's lowered picture (two tries of 13 s), so your own resolution is back. Move the slider or re-select the mode to try again.";return;
  case L::Latched:if(lowered)restore(fork);note=L"Resolution lever released (the bridge did not find VRChat's lowered picture); your own resolution is in use. Move the slider or re-select the mode to try again.";return;
  case L::Settling:hint(lever.expectedW(),lever.expectedH());return;
  case L::Waiting:hint(lever.expectedW(),lever.expectedH());note=L"Resolution lowered; waiting for the bridge to find VRChat's picture.";return;
  default:break;}
  // Steady: the picture is verified at the size the lever wants.
  hint(lever.expectedW(),lever.expectedH());
  int refW=nativeW>0?nativeW:panelW;proxyFactor=float(std::clamp(std::round(100.*refW/obsW)/100.,1.,3.));fork.factor(proxyFactor);
  wchar_t text[200];swprintf(text,200,L"VRChat eye %dx%d (%.0f%% of %dx%d pixels), presented at x%.2f.",obsW,obsH,100.*obsW*obsH/std::max(1,refW*(nativeH>0?nativeH:panelH)),refW,nativeH>0?nativeH:panelH,proxyFactor);note=text;
 }
};
// One SteamVR frame timing. GetFrameTimings has one entry per app frame (a frame SteamVR shows twice has one entry with
// presents 2), so the entries' rate is VRChat's frame rate. at: the entry's system time (s). interval is SteamVR's
// m_flClientFrameIntervalMs, which is not the app frame interval (it read 13.1 ms at 40 fps on 2026-11-11).
struct Sample {double app,compositor,total,interval;uint32_t presents,dropped,reprojection;double at=0;};
// Frames per second over the samples within the last window seconds (0 with fewer than two samples).
inline double frameRate(const std::vector<Sample>& s,double window=2.0){
 if(s.size()<2)return 0;const double last=s.back().at;size_t first=s.size()-1;while(first>0&&s[first-1].at>=last-window)first--;
 const double span=last-s[first].at;return span>0?double(s.size()-1-first)/span:0;
}
inline double percentile(std::vector<double> v,double p){if(v.empty())return 0;std::sort(v.begin(),v.end());return v[std::min(v.size()-1,size_t(p*(v.size()-1)+.5))];}
struct Summary {size_t frames=0;double app=0,app90=0,compositor=0,compositor90=0,total=0,interval=0,reprojected=0,dropped=0;};
inline Summary summarize(const std::vector<Sample>& s){
 Summary r;r.frames=s.size();if(s.empty())return r;std::vector<double> a,c,t,i;size_t reproj=0,drop=0;
 for(auto& x:s){a.push_back(x.app);c.push_back(x.compositor);t.push_back(x.total);i.push_back(x.interval);reproj+=x.presents>1||(x.reprojection&(vr::VRCompositor_ReprojectionReason_Cpu|vr::VRCompositor_ReprojectionReason_Gpu|vr::VRCompositor_ReprojectionMotion))?1:0;/* (async mode and prediction bits are set every frame) */drop+=x.dropped;}
 r.app=percentile(a,.5);r.app90=percentile(a,.9);r.compositor=percentile(c,.5);r.compositor90=percentile(c,.9);r.total=percentile(t,.5);r.interval=percentile(i,.5);r.reprojected=double(reproj)/s.size();r.dropped=double(drop);return r;
}
struct FrameTimer {
 double lastAt=0;std::vector<Sample> recent;ULONGLONG newAt=0;   // newAt: GetTickCount64 of the last poll that found new frames
 // New frames since the last call (SteamVR keeps the last 128).
 // (dlssflow4-4: a frame is new when its own system time is later than the newest one seen. The frame index was the key
 // before; it restarts with the compositor and a stale high index left in the 128-frame ring kept every new frame
 // "seen", so the launcher said "VRChat: no new frames in the last second." while VRChat ran. System time is QPC-based
 // and only moves forward; a newest frame more than 2 s before the last one seen means SteamVR restarted: start over.
 // When GetFrameTimings fills nothing, the single latest timing is read instead.)
 std::vector<Sample> poll(){
  std::vector<Sample> out;if(!vr::VRCompositor())return out;vr::Compositor_FrameTiming f[128];for(auto& x:f)x.m_nSize=sizeof(vr::Compositor_FrameTiming);
  uint32_t n=vr::VRCompositor()->GetFrameTimings(f,128);
  if(n==0&&vr::VRCompositor()->GetFrameTiming(&f[0],0))n=1;
  n=std::min<uint32_t>(n,128);
  double newest=0;for(uint32_t k=0;k<n;k++)newest=std::max(newest,f[k].m_flSystemTimeInSeconds);
  if(n>0&&newest>0&&newest<lastAt-2.0){lastAt=0;recent.clear();}
  for(uint32_t k=0;k<n;k++){if(!(f[k].m_flSystemTimeInSeconds>lastAt))continue;out.push_back({double(f[k].m_flPreSubmitGpuMs+f[k].m_flPostSubmitGpuMs),double(f[k].m_flCompositorRenderGpuMs),double(f[k].m_flTotalRenderGpuMs),double(f[k].m_flClientFrameIntervalMs),f[k].m_nNumFramePresents,f[k].m_nNumDroppedFrames,f[k].m_nReprojectionFlags,f[k].m_flSystemTimeInSeconds});}
  std::sort(out.begin(),out.end(),[](const Sample& a,const Sample& b){return a.at<b.at;});if(!out.empty())newAt=GetTickCount64();
  lastAt=std::max(lastAt,newest);
  recent.insert(recent.end(),out.begin(),out.end());if(recent.size()>270)recent.erase(recent.begin(),recent.end()-270);return out;
 }
};
// Phases: settle then record, native and DLSS alternating, twice. Native: avatar's DLSSFLOW3Enabled off
// (its carrier pass stops), Original, VRChat at its own resolution. DLSS: avatar on, DLSS mode,
// lowered resolution when that option is on.
// Schema 4 (image-quality Step 12): the GPU cost is Windows' GPU engine time per process (src/gpu_process_time.h) for
// VRChat.exe and vrcompositor.exe, which hosts the bridge, read at the start and end of each recording phase. It counts
// only each process's own work, so it needs no sampling and cannot include other processes' work.
// The bridge's timed draws (below, schema 3's measure) are kept as a diagnostic. Offline (Step 12) they read 2 to 3
// times the bridge's real cost on an idle GPU, because the 250 ms sampler times the first draw of a compositor tick,
// which is the one that runs NGX, and about 2.5 times under a competing load, which the spans include.
// The bridge's GPU work between two status.json snapshots, in ms per second: per stream, the mean GPU time of one draw
// (the change in tickGpuAvgMs x tickGpuSamples over the change in tickGpuSamples; one draw is timed every 250 ms) times
// the draws (readAttempts) made in between. SteamVR's compositor GPU time does not include the bridge: on 2026-11-11 it
// read 0.15 ms native and 0.16 ms with DLSS, while the bridge's draws cost milliseconds.
struct BridgeCost {double msPerSecond=0;double drawMs=0;double drawsPerSecond=0;bool valid=false;};
inline std::vector<std::wstring> statusStreams(const std::wstring& json);
inline BridgeCost bridgeCost(const std::wstring& before,const std::wstring& after,double seconds);
// A JSON object or array value by key, braces balanced ("null" when absent).
inline std::wstring jsonObject(const std::wstring& json,const wchar_t* name){
 std::wstring key=L"\""+std::wstring(name)+L"\":";auto p=json.find(key);if(p==std::wstring::npos)return L"null";p+=key.size();
 if(p>=json.size()||(json[p]!=L'{'&&json[p]!=L'['))return L"null";int depth=0;for(size_t e=p;e<json.size();e++){if(json[e]==L'{'||json[e]==L'[')depth++;else if((json[e]==L'}'||json[e]==L']')&&--depth==0)return json.substr(p,e-p+1);}return L"null";
}
struct Benchmark {
 static constexpr int kPhases=8;static constexpr ULONGLONG kSettleMs[2]={8000,14000},kRecordMs=15000;
 int phase=-1;ULONGLONG phaseAt=0;std::vector<Sample> records[kPhases];std::wstring bridgeAtStart[kPhases],bridgeAtEnd[kPhases];ULONGLONG recordedMs[kPhases]{};
 // Windows GPU time per recording phase: snapshots at its start and end and the two processes' ids at the start.
 gputime::Snapshot gpuAtStart[kPhases],gpuAtEnd[kPhases];std::vector<uint32_t> compositorPids[kPhases],vrchatPids[kPhases];
 gputime::Reader gpuReader;bool readGpu=true;   // (the test fills the snapshots itself)
 // The busiest engine fraction from which the report calls the GPU near saturation. Windows' engine time reads about
 // 10% low: offline (Step 12) one process keeping the GPU fully queued read 0.90.
 static constexpr double kSaturated=.85;
 // control.ini (set by main.cpp): each DLSS recording phase starts a drawTiming window in the bridge
 // (src/d2_draw_timing.h), every draw timed for 12 s; its summary is read from status.json at the phase's end.
 std::wstring ini;bool timingStarted[kPhases]{};
 std::wstring result;std::wstring reportPath;double saving=0;bool passed=false;
 bool running()const{return phase>=0;}
 bool dlss()const{return phase>=0&&(phase/2)%2==1;}
 bool recording()const{return phase>=0&&phase%2==1;}
 void start(){phase=0;phaseAt=GetTickCount64();for(auto& r:records)r.clear();for(auto& b:bridgeAtStart)b.clear();for(auto& b:bridgeAtEnd)b.clear();std::fill(std::begin(recordedMs),std::end(recordedMs),0);
  for(int k=0;k<kPhases;k++){gpuAtStart[k]=gpuAtEnd[k]={};compositorPids[k].clear();vrchatPids[k].clear();timingStarted[k]=false;}
  result=L"Benchmark running: stand still, look at the same busy view, do not touch the menus.";}
 // Returns true when the phase changed (the caller re-applies the mode for the new phase).
 bool tick(const std::vector<Sample>& fresh,const std::wstring& bridgeStatus){
  if(phase<0)return false;auto now=GetTickCount64();
  if(recording()){
   if(bridgeAtStart[phase].empty())bridgeAtStart[phase]=bridgeStatus;
   // Each guarded by its own state: an unreadable status.json (empty) must not retake the start snapshot every tick.
   if(readGpu&&!gpuAtStart[phase].valid){compositorPids[phase]=gputime::processIds(L"vrcompositor.exe");vrchatPids[phase]=gputime::processIds(L"VRChat.exe");gpuAtStart[phase]=gpuReader.take();}
   if(!timingStarted[phase]){timingStarted[phase]=true;if(dlss()&&!ini.empty()){WritePrivateProfileStringW(L"DLSSFLOW3",L"drawTimingSeconds",L"12",ini.c_str());WritePrivateProfileStringW(L"DLSSFLOW3",L"drawTiming",std::to_wstring(GetTickCount()&0x7fffffffu).c_str(),ini.c_str());}}
   records[phase].insert(records[phase].end(),fresh.begin(),fresh.end());}
  ULONGLONG length=recording()?kRecordMs:kSettleMs[dlss()?1:0];if(now-phaseAt<length)return false;
  if(recording()){bridgeAtEnd[phase]=bridgeStatus;recordedMs[phase]=now-phaseAt;if(readGpu)gpuAtEnd[phase]=gpuReader.take();}phase++;phaseAt=now;if(phase<kPhases)return true;phase=-1;return true;
 }
 static std::wstring field(const std::wstring& json,const wchar_t* name){std::wstring key=L"\""+std::wstring(name)+L"\"";auto p=json.find(key);if(p==std::wstring::npos)return L"";p=json.find(L':',p);if(p==std::wstring::npos)return L"";p=json.find_first_not_of(L" ",p+1);if(p==std::wstring::npos)return L"";if(json[p]==L'"'){auto e=json.find(L'"',p+1);return json.substr(p+1,e-p-1);}auto e=json.find_first_of(L",}]",p);return json.substr(p,e-p);}
 // One half (native or DLSS): the processes' GPU time per second over its two recording phases, weighted by length.
 struct Half{bool valid=true;double vrchat=0,compositor=0,busiest=0,seconds=0;std::map<std::wstring,double> vrchatTypes,compositorTypes;};
 Half half(bool d)const{
  Half h;for(int k=d?3:1;k<kPhases;k+=4){auto c=gputime::use(gpuAtStart[k],gpuAtEnd[k],compositorPids[k]),v=gputime::use(gpuAtStart[k],gpuAtEnd[k],vrchatPids[k]);
   if(!c.valid||!v.valid||compositorPids[k].empty()||vrchatPids[k].empty()||c.seconds*1000<.5*double(recordedMs[k])){h.valid=false;continue;}const double w=c.seconds;
   h.vrchat+=v.main*w;h.compositor+=c.main*w;h.busiest+=gputime::busiest(gpuAtStart[k],gpuAtEnd[k])*w;h.seconds+=w;for(auto& [t,ms]:v.msPerSecond)h.vrchatTypes[t]+=ms*w;for(auto& [t,ms]:c.msPerSecond)h.compositorTypes[t]+=ms*w;}
  if(h.seconds<=0){h.valid=false;return h;}h.vrchat/=h.seconds;h.compositor/=h.seconds;h.busiest/=h.seconds;for(auto& [t,ms]:h.vrchatTypes)ms/=h.seconds;for(auto& [t,ms]:h.compositorTypes)ms/=h.seconds;return h;
 }
 // The GPU cost of one VRChat frame in each half: VRChat's and the compositor's (with the bridge) process time per
 // second over VRChat's frame rate. The two halves are compared per frame because VRChat may run at a different frame
 // rate in each (2026-11-11: 80 fps native, 40 fps DLSS). The frame rates are reported beside the saving: a saving
 // with fewer frames is not headroom.
 void finish(const std::wstring& folder,int scale,bool lowered,const std::wstring& preset){
  std::vector<Sample> native,dl;double nativeSeconds=0,dlssSeconds=0;
  for(int k=1;k<kPhases;k+=2){const bool d=(k/2)%2;(d?dl:native).insert((d?dl:native).end(),records[k].begin(),records[k].end());(d?dlssSeconds:nativeSeconds)+=recordedMs[k]/1000.;}
  auto n=summarize(native),d=summarize(dl);
  const double nativeFps=nativeSeconds>0?n.frames/nativeSeconds:0,dlssFps=dlssSeconds>0?d.frames/dlssSeconds:0;
  // The process measure.
  const Half pn=half(false),pd=half(true);const bool processValid=pn.valid&&pd.valid&&nativeFps>0&&dlssFps>0;
  const double nativeFrame=processValid?(pn.vrchat+pn.compositor)/nativeFps:0,dlssFrame=processValid?(pd.vrchat+pd.compositor)/dlssFps:0;
  const double bridgePerSecond=processValid?pd.compositor-pn.compositor:0,bridgePerFrame=processValid?bridgePerSecond/dlssFps:0;
  const double saving=processValid&&nativeFrame>0?1-dlssFrame/nativeFrame:0;
  const bool rateKept=nativeFps>0&&dlssFps>=.95*nativeFps;
  this->saving=saving;passed=processValid&&saving>=.25;
  // Diagnostics: the bridge's timed draws (schema 3), NGX evaluations per second and the every-draw timing windows.
  double timedMsPerSecond=0,timedDrawMs=0,timedDraws=0,weighted=0,ngxPerSecond=0,ngxSeconds=0;bool timedValid=true;std::wstring drawTiming=L"[";
  for(int k=3;k<kPhases;k+=4){const double w=recordedMs[k]/1000.;auto c=bridgeCost(bridgeAtStart[k],bridgeAtEnd[k],w);
   if(c.valid){timedMsPerSecond+=c.msPerSecond*w;timedDrawMs+=c.drawMs*w;timedDraws+=c.drawsPerSecond*w;weighted+=w;}else timedValid=false;
   if(!bridgeAtStart[k].empty()&&field(bridgeAtStart[k],L"sessionId")==field(bridgeAtEnd[k],L"sessionId")&&w>0){ngxPerSecond+=_wtof(field(bridgeAtEnd[k],L"ngxEvaluations").c_str())-_wtof(field(bridgeAtStart[k],L"ngxEvaluations").c_str());ngxSeconds+=w;}
   auto before=jsonObject(bridgeAtStart[k],L"drawTiming"),after=jsonObject(bridgeAtEnd[k],L"drawTiming");drawTiming+=(drawTiming.size()>1?L",":L"")+(after!=L"null"&&after!=before?after:std::wstring(L"null"));}
  drawTiming+=L"]";
  if(weighted>0){timedMsPerSecond/=weighted;timedDrawMs/=weighted;timedDraws/=weighted;}else timedValid=false;
  if(ngxSeconds>0)ngxPerSecond/=ngxSeconds;
  const double timedPerFrame=timedValid&&dlssFps>0?timedMsPerSecond/dlssFps:0;
  SYSTEMTIME t;GetLocalTime(&t);wchar_t name[96];swprintf(name,96,L"\\benchmark-%04d%02d%02d-%02d%02d%02d.json",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);reportPath=folder+name;
  std::wstring last=bridgeAtEnd[7].empty()?bridgeAtEnd[3]:bridgeAtEnd[7];
  auto ascii=[](const std::wstring& w){std::string s;for(wchar_t c:w)s+=char(c<128?c:'?');return s;};
  auto types=[&](const std::map<std::wstring,double>& m){std::string s="{";for(auto& [k,v]:m){char b[96];snprintf(b,96,"%s\"%s\":%.3f",s.size()>1?",":"",ascii(k).c_str(),v);s+=b;}return s+"}";};
  {std::ofstream f(reportPath);auto s=[&](const char* label,const Summary& x,double fps,const Half& p){char b[1400];snprintf(b,1400,"\"%s\":{\"frames\":%zu,\"framesPerSecond\":%.2f,\"processGpuMsPerFrame\":%.3f,\"vrchatProcessGpuMsPerSecond\":%.2f,\"compositorProcessGpuMsPerSecond\":%.2f,\"busiestGpuEngine\":%.4f,\"vrchatProcessGpuByType\":%s,\"compositorProcessGpuByType\":%s,\"appGpuMs\":%.3f,\"appGpuP90Ms\":%.3f,\"compositorGpuMs\":%.3f,\"compositorGpuP90Ms\":%.3f,\"totalRenderGpuMs\":%.3f,\"steamvrClientFrameIntervalMs\":%.3f,\"reprojectedFraction\":%.4f,\"droppedFrames\":%.0f}",
    label,x.frames,fps,p.valid&&fps>0?(p.vrchat+p.compositor)/fps:0.,p.vrchat,p.compositor,p.busiest,types(p.vrchatTypes).c_str(),types(p.compositorTypes).c_str(),x.app,x.app90,x.compositor,x.compositor90,x.total,x.interval,x.reprojected,x.dropped);return std::string(b);};
   char head[1400];snprintf(head,1400,"{\"schema\":4,\"scale\":%d,\"resolutionLowered\":%s,\"presetSetting\":\"%ls\",\"gpuSaving\":%.4f,\"gpuSavingMeasure\":\"GPU ms per VRChat frame from Windows' GPU engine time per process (shader engines): VRChat.exe + vrcompositor.exe, which hosts the bridge\",\"processGpuMeasured\":%s,\"bridgeProcessGpuMsPerSecond\":%.2f,\"bridgeProcessGpuMsPerFrame\":%.3f,\"bridgeMeasure\":\"vrcompositor.exe GPU time in the DLSS half minus the native half\",\"ngxEvaluationsPerSecond\":%.2f,\"frameRateKept\":%s,\"successBar\":0.25,\"passed\":%s,"
    "\"timedDraws\":{\"measured\":%s,\"bridgeGpuMsPerSecond\":%.3f,\"bridgeDrawGpuMs\":%.3f,\"bridgeDrawsPerSecond\":%.1f,\"bridgeGpuMsPerFrame\":%.3f,\"note\":\"schema 3's measure, a diagnostic: one draw per stream every 250 ms timed with GPU timestamps; biased towards the NGX draw and including other processes' GPU work\"},",
    scale,lowered?"true":"false",preset.c_str(),saving,processValid?"true":"false",bridgePerSecond,bridgePerFrame,ngxPerSecond,rateKept?"true":"false",passed?"true":"false",timedValid?"true":"false",timedMsPerSecond,timedDrawMs,timedDraws,timedPerFrame);
   const auto bridge=ascii(last);f<<head<<"\"drawTiming\":"<<ascii(drawTiming)<<","<<s("native",n,nativeFps,pn)<<","<<s("dlss",d,dlssFps,pd)<<",\"bridgeStatusAtEnd\":"<<(bridge.empty()?"null":bridge)<<"}";}
  wchar_t rate[240];
  if(rateKept)swprintf(rate,240,L"VRChat %.0f fps native, %.0f fps DLSS.",nativeFps,dlssFps);
  else swprintf(rate,240,L"VRChat ran at %.0f fps with DLSS against %.0f fps native: DLSS cost frames, so the saving is not headroom.",dlssFps,nativeFps);
  wchar_t busy[160]=L"";if(processValid&&std::max(pn.busiest,pd.busiest)>=kSaturated)swprintf(busy,160,L" The GPU was near saturation (busiest engine by Windows time, which reads about 10%% low, %.0f%% native, %.0f%% DLSS).",100*pn.busiest,100*pd.busiest);
  wchar_t text[1100];
  if(processValid)swprintf(text,1100,L"Benchmark: %ls GPU per VRChat frame (Windows process time): native %.2f ms (VRChat %.2f + compositor %.2f); DLSS %.2f ms (VRChat %.2f + compositor with bridge %.2f). Bridge %.2f ms per frame (compositor, DLSS minus native), %.0f NGX evaluations/s, driver preset override '%ls'. GPU saving %.0f%% (bar 25%%: %ls).%ls Report: %ls",
   rate,nativeFrame,pn.vrchat/nativeFps,pn.compositor/nativeFps,dlssFrame,pd.vrchat/dlssFps,pd.compositor/dlssFps,bridgePerFrame,ngxPerSecond,field(last,L"driverPresetOverride").c_str(),100*saving,saving>=.25?L"met":L"not met",busy,reportPath.c_str());
  else swprintf(text,1100,L"Benchmark: %ls Windows' GPU time for VRChat and the compositor was not available in every recording phase (did VRChat or SteamVR restart?), so no GPU saving is stated (SteamVR's timings: VRChat %.2f ms native, %.2f ms DLSS). Report: %ls",rate,n.app,d.app,reportPath.c_str());
  result=text;
 }
};
inline std::vector<std::wstring> statusStreams(const std::wstring& json){
 std::vector<std::wstring> out;auto p=json.find(L"\"streams\":[");if(p==std::wstring::npos)return out;p+=11;
 while(p<json.size()&&json[p]!=L']'){auto b=json.find(L'{',p);if(b==std::wstring::npos)break;int depth=0;size_t e=b;
  for(;e<json.size();e++){if(json[e]==L'{')depth++;else if(json[e]==L'}'&&--depth==0)break;}if(e>=json.size())break;out.push_back(json.substr(b,e-b+1));p=e+1;while(p<json.size()&&(json[p]==L','||json[p]==L' '))p++;}
 return out;
}
inline BridgeCost bridgeCost(const std::wstring& before,const std::wstring& after,double seconds){
 BridgeCost c;if(before.empty()||after.empty()||seconds<=0)return c;
 if(Benchmark::field(before,L"sessionId")!=Benchmark::field(after,L"sessionId"))return c;
 auto key=[](const std::wstring& s){return Benchmark::field(s,L"key");};auto number=[](const std::wstring& s,const wchar_t* name){return _wtof(Benchmark::field(s,name).c_str());};
 auto a=statusStreams(before),b=statusStreams(after);double timedMs=0,timed=0,draws=0;
 for(auto& end:b){const std::wstring* begin=nullptr;for(auto& s:a)if(key(s)==key(end))begin=&s;
  const double s0=begin?number(*begin,L"tickGpuSamples"):0,s1=number(end,L"tickGpuSamples"),m0=begin?number(*begin,L"tickGpuAvgMs"):0,m1=number(end,L"tickGpuAvgMs");
  const double r0=begin?number(*begin,L"readAttempts"):0,r1=number(end,L"readAttempts");
  if(s1<s0||r1<r0)return c;const double dn=s1-s0,dr=r1-r0;if(dn<=0||dr<=0)continue;
  const double drawMs=(m1*s1-m0*s0)/dn;if(!(drawMs>=0))return c;timedMs+=drawMs*dr;timed+=dn;draws+=dr;}
 if(draws<=0||timed<4)return c;
 c.msPerSecond=timedMs/seconds;c.drawMs=timedMs/draws;c.drawsPerSecond=draws/seconds;c.valid=true;return c;
}
}
