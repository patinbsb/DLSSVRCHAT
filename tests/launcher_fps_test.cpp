// The launcher's frame-rate readout and benchmark arithmetic (src/launcher_fps.h): VRChat's fps from the SteamVR frame
// timings, the bridge's timed-draw cost from two status.json snapshots (schema 3, now a diagnostic), and the benchmark's
// per-frame GPU saving from Windows' process GPU time (schema 4) with both frame rates reported. The 2026-11-11 headset benchmark (80 fps native, 40 fps DLSS,
// compositor 0.15 / 0.16 ms) is the regression case: its old "32% saving" left out the bridge and the halved rate.
#include "launcher_fps.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
static int g_fail=0;
static void expect(bool ok,const std::string& what){printf("  %s %s\n",ok?"ok  ":"FAIL",what.c_str());if(!ok)g_fail++;}
static std::vector<fps::Sample> frames(size_t n,double fps,double app,double compositor,double start=100){
 std::vector<fps::Sample> v;for(size_t k=0;k<n;k++){fps::Sample s{app,compositor,app+compositor,13.1,1,0,0};s.at=start+k/fps;v.push_back(s);}return v;
}
// A status.json with two eye streams (keys 1 and 2), each with its draw count and timed draws.
static std::wstring status(int session,double drawMs,double samples,double draws){
 std::wostringstream s;s<<L"{\"sessionId\":"<<session<<L",\"dlssGpuMs\":1.6,\"driverPresetOverride\":\"\",\"streams\":[";
 for(int key=1;key<=2;key++)s<<(key>1?L",":L"")<<L"{\"key\":"<<key<<L",\"readAttempts\":"<<draws<<L",\"tickGpuAvgMs\":"<<drawMs<<L",\"tickGpuSamples\":"<<samples<<L",\"outcomes\":[0,1],\"nested\":{\"a\":1}}";
 s<<L"]}";return s.str();
}
static std::string readAll(const std::wstring& path){std::ifstream f{std::filesystem::path(path)};std::stringstream s;s<<f.rdbuf();return s.str();}
// live <folder>: the benchmark's real path (Benchmark::tick with live Windows GPU time and the process lookup by name)
// through all eight phases, about 104 s, with synthetic 80 fps frame timings. Run it with processes named VRChat.exe
// and vrcompositor.exe loading the GPU (copies of dlssflow3_replay.exe running "burn"); it prints the report path.
static int live(const std::wstring& folder){
 fps::Benchmark b;b.start();double at=0;int phases=0;
 while(b.running()){std::vector<fps::Sample> fresh;for(int k=0;k<16;k++){fps::Sample s{3,.15,3.15,12.5,1,0,0};s.at=at;at+=1/80.;fresh.push_back(s);}
  if(b.tick(fresh,L""))printf("  phase %d\n",++phases),fflush(stdout);Sleep(200);}
 for(int k=1;k<8;k+=2){auto v=gputime::use(b.gpuAtStart[k],b.gpuAtEnd[k],b.vrchatPids[k]),c=gputime::use(b.gpuAtStart[k],b.gpuAtEnd[k],b.compositorPids[k]);
  printf("  phase %d: %.2f s, VRChat %s %.1f ms/s (%zu pids), compositor %s %.1f ms/s (%zu pids), %zu frames, recorded %llu ms\n",k,v.seconds,v.valid?"valid":"INVALID",v.main,b.vrchatPids[k].size(),c.valid?"valid":"INVALID",c.main,b.compositorPids[k].size(),b.records[k].size(),(unsigned long long)b.recordedMs[k]);}
 b.finish(folder,4,true,L"Auto");printf("%ls\n%ls\n",b.result.c_str(),b.reportPath.c_str());return 0;
}
int main(int argc,char** argv){
 if(argc>2&&std::string(argv[1])=="live"){std::string f=argv[2];return live(std::wstring(f.begin(),f.end()));}
 {auto v=frames(161,80,3,0.15);expect(std::abs(fps::frameRate(v,2.0)-80)<.5,"80 fps from 80 frame timings a second");
  auto w=frames(81,40,3,0.15);expect(std::abs(fps::frameRate(w,2.0)-40)<.5,"40 fps from 40 frame timings a second");
  auto x=frames(400,80,3,0.15);expect(std::abs(fps::frameRate(x,1.0)-80)<1,"only the last window counts");
  expect(fps::frameRate(frames(1,80,3,.15))==0,"one timing: no rate");}
 {// Two streams; between the snapshots each made 600 draws and 40 more timed draws at 0.7 ms (the mean went 0.5 -> 0.6 over 40 -> 80).
  auto c=fps::bridgeCost(status(7,.5,40,1000),status(7,.6,80,1600),15);
  expect(c.valid,"bridge cost measured");
  expect(std::abs(c.drawMs-.7)<1e-6,"mean draw cost from the change in the timed draws");
  expect(std::abs(c.drawsPerSecond-80)<1e-6,"draws per second over both streams");
  expect(std::abs(c.msPerSecond-56)<1e-6,"bridge ms per second = draws x mean draw cost / seconds");
  expect(!fps::bridgeCost(status(7,.5,40,1000),status(8,.6,80,1600),15).valid,"a new bridge session between the snapshots: not measured");
  expect(!fps::bridgeCost(L"",status(7,.6,80,1600),15).valid,"no start snapshot: not measured");}
 {// Schema 4: the GPU cost from Windows' process times. Compositor pid 10, VRChat pid 20, one 3D engine; 15 s phases.
  // Native: VRChat 240 ms/s, compositor 12 ms/s at 79.8 fps (3.158 ms a frame). DLSS: VRChat 80 ms/s, compositor with the
  // bridge 156 ms/s at 40 fps (5.900 ms a frame): the bridge is 144 ms/s, 3.6 ms a frame. The timed draws (schema 3's
  // measure) are a diagnostic beside it.
  auto snap=[](double atMs,double vrchat,double compositor){gputime::Snapshot s;s.valid=true;s.atMs=atMs;
   s.engines.push_back({10,L"0x0_0x1_0",0,L"3d",uint64_t(compositor*1e4)});s.engines.push_back({20,L"0x0_0x1_0",0,L"3d",uint64_t(vrchat*1e4)});
   s.engines.push_back({20,L"0x0_0x1_0",3,L"copy",uint64_t(vrchat*1e3)});return s;};
  auto setup=[&](fps::Benchmark& b,double dlssVrchat,double dlssCompositor){b.start();b.phase=-1;b.readGpu=false;const double seconds=15;double vr=1000,co=1000;
   for(int k=1;k<8;k+=2){const bool dlss=(k/2)%2;b.recordedMs[k]=15000;
    b.records[k]=dlss?frames(600,40,2.098,.164):frames(1197,80,3.186,.153);
    const double v=dlss?dlssVrchat:240,c=dlss?dlssCompositor:12;
    b.gpuAtStart[k]=snap(k*20000.,vr,co);vr+=v*seconds;co+=c*seconds;b.gpuAtEnd[k]=snap(k*20000.+15000,vr,co);b.compositorPids[k]={10};b.vrchatPids[k]={20};
    if(dlss){b.bridgeAtStart[k]=status(7,.6,100*k,10000*k);b.bridgeAtEnd[k]=status(7,.6,100*k+60,10000*k+40*6*seconds/2);}}};
  auto folder=std::filesystem::temp_directory_path()/"dlssflow3_launcher_fps_test";std::filesystem::create_directories(folder);
  fps::Benchmark b;setup(b,80,156);b.finish(folder.wstring(),4,true,L"Auto");
  const auto json=readAll(b.reportPath);
  expect(json.find("\"schema\":4")!=std::string::npos&&json.find("\"processGpuMeasured\":true")!=std::string::npos,"schema 4, measured from process times");
  expect(json.find("\"bridgeProcessGpuMsPerSecond\":144.00")!=std::string::npos&&json.find("\"bridgeProcessGpuMsPerFrame\":3.600")!=std::string::npos,"bridge = compositor DLSS minus native, per second and per VRChat frame");
  expect(json.find("\"processGpuMsPerFrame\":3.158")!=std::string::npos&&json.find("\"processGpuMsPerFrame\":5.900")!=std::string::npos,"GPU per VRChat frame in each half");
  expect(b.saving<0&&!b.passed,"DLSS costs more GPU per frame: no saving");
  expect(json.find("\"framesPerSecond\":79.80")!=std::string::npos&&json.find("\"framesPerSecond\":40.00")!=std::string::npos,"both frame rates in the report");
  expect(json.find("\"frameRateKept\":false")!=std::string::npos,"the halved frame rate is flagged");
  expect(json.find("\"timedDraws\":{\"measured\":true")!=std::string::npos&&json.find("\"bridgeGpuMsPerFrame\":3.600")!=std::string::npos,"the timed draws stay as a diagnostic");
  expect(json.find("\"vrchatProcessGpuByType\":{\"3d\":80.000,\"copy\":8.000}")!=std::string::npos,"engine types reported apart; copy is not in the main figure");
  expect(json.find("\"busiestGpuEngine\":0.2520")!=std::string::npos,"busiest engine: both processes on the one 3D engine");
  expect(b.result.find(L"DLSS cost frames")!=std::wstring::npos&&b.result.find(L"Bridge 3.60 ms per frame")!=std::wstring::npos,"the result line says DLSS cost frames and gives the bridge");
  // A real saving: DLSS VRChat 80 + compositor 40 ms/s at 40 fps = 3.0 ms a frame against 3.158.
  fps::Benchmark p;setup(p,80,40);p.finish(folder.wstring(),4,true,L"Auto");
  expect(std::abs(p.saving-(1-3.0/(252/79.8)))<1e-3&&!p.passed,"saving from process time per frame (5%: below the bar)");
  // VRChat restarted during a phase: its pid is gone at the end, so nothing is stated.
  fps::Benchmark r;setup(r,80,156);r.gpuAtEnd[5].engines.pop_back();r.gpuAtEnd[5].engines.pop_back();r.finish(folder.wstring(),4,true,L"Auto");
  expect(!r.passed&&r.result.find(L"no GPU saving is stated")!=std::wstring::npos,"a process missing at a phase's end: no saving claimed");
  // Snapshots spanning far less than the phase (the start snapshot retaken late): not measured.
  fps::Benchmark q;setup(q,80,156);q.gpuAtStart[3].atMs=q.gpuAtEnd[3].atMs-10;q.finish(folder.wstring(),4,true,L"Auto");
  expect(!q.passed&&q.result.find(L"no GPU saving is stated")!=std::wstring::npos,"a phase's snapshots 10 ms apart: no saving claimed");
  // Without any process snapshots no saving is stated.
  fps::Benchmark c;c.start();c.phase=-1;c.readGpu=false;for(int k=1;k<8;k+=2){c.recordedMs[k]=15000;c.records[k]=frames(1197,80,3,.15);}
  c.finish(folder.wstring(),4,true,L"Auto");
  expect(!c.passed&&c.result.find(L"no GPU saving is stated")!=std::wstring::npos,"no process time: no saving claimed");
  expect(c.result.find(L"80 fps native, 80 fps DLSS")!=std::wstring::npos,"equal rates are stated plainly");
  // The draw-timing window's summary (a new window between the phase's two status snapshots) is copied into the report.
  fps::Benchmark w;setup(w,80,156);w.bridgeAtEnd[3].insert(1,L"\"drawTiming\":{\"window\":3,\"meanSpanMs\":0.7},");w.finish(folder.wstring(),4,true,L"Auto");
  expect(readAll(w.reportPath).find("\"drawTiming\":[{\"window\":3,\"meanSpanMs\":0.7},null]")!=std::string::npos,"the every-draw timing summary per DLSS phase");
  // Engine instance names as Windows gives them.
  {gputime::Engine e;expect(gputime::parse(L"pid_1364_luid_0x00000000_0x00013894_phys_0_eng_0_engtype_3D",e)&&e.pid==1364&&e.engine==0&&e.type==L"3d"&&e.adapter==L"0x00000000_0x00013894_0","PDH instance name parsed (type lower-cased)");}
  std::filesystem::remove_all(folder);}
 {// Headset panel size detection and non-Index effectiveBase / targetNative portability.
  struct FakeSys:vr::IVRSystem{
   uint32_t rw=2016,rh=2240;
   FakeSys(uint32_t w,uint32_t h):rw(w),rh(h){}
   void GetRecommendedRenderTargetSize(uint32_t* w,uint32_t* h)override{*w=rw;*h=rh;}
   vr::HmdMatrix44_t GetProjectionMatrix(vr::EVREye,float,float)override{return {};}
   void GetProjectionRaw(vr::EVREye,float*,float*,float*,float*)override{}
   bool ComputeDistortion(vr::EVREye,float,float,vr::DistortionCoordinates_t*)override{return false;}
   bool ComputeDistortionSet(vr::EVREye,vr::EVRDistortionChannel,bool,uint32_t,const vr::DistortionCoordinate_t*,vr::DistortionCoordinate_t*)override{return false;}
   vr::HmdMatrix34_t GetEyeToHeadTransform(vr::EVREye)override{return {};}
   bool GetTimeSinceLastVsync(float*,uint64_t*)override{return false;}
   int32_t GetD3D9AdapterIndex()override{return 0;}
   void GetDXGIOutputInfo(int32_t*)override{}
   void GetOutputDevice(uint64_t*,vr::ETextureType,VkInstance_T*)override{}
   bool IsDisplayOnDesktop()override{return false;}
   bool SetDisplayVisibility(bool)override{return false;}
   void GetDeviceToAbsoluteTrackingPose(vr::ETrackingUniverseOrigin,float,vr::TrackedDevicePose_t*,uint32_t)override{}
   vr::HmdMatrix34_t GetSeatedZeroPoseToStandingAbsoluteTrackingPose()override{return {};}
   vr::HmdMatrix34_t GetRawZeroPoseToStandingAbsoluteTrackingPose()override{return {};}
   uint32_t GetSortedTrackedDeviceIndicesOfClass(vr::ETrackedDeviceClass,vr::TrackedDeviceIndex_t*,uint32_t,vr::TrackedDeviceIndex_t)override{return 0;}
   vr::EDeviceActivityLevel GetTrackedDeviceActivityLevel(vr::TrackedDeviceIndex_t)override{return vr::k_EDeviceActivityLevel_Unknown;}
   void ApplyTransform(vr::TrackedDevicePose_t*,const vr::TrackedDevicePose_t*,const vr::HmdMatrix34_t*)override{}
   vr::TrackedDeviceIndex_t GetTrackedDeviceIndexForControllerRole(vr::ETrackedControllerRole)override{return 0;}
   vr::ETrackedControllerRole GetControllerRoleForTrackedDeviceIndex(vr::TrackedDeviceIndex_t)override{return vr::TrackedControllerRole_Invalid;}
   vr::ETrackedDeviceClass GetTrackedDeviceClass(vr::TrackedDeviceIndex_t)override{return vr::TrackedDeviceClass_Invalid;}
   bool IsTrackedDeviceConnected(vr::TrackedDeviceIndex_t)override{return false;}
   bool GetBoolTrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,vr::ETrackedPropertyError*)override{return false;}
   float GetFloatTrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,vr::ETrackedPropertyError*)override{return 0;}
   int32_t GetInt32TrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,vr::ETrackedPropertyError*)override{return 0;}
   uint64_t GetUint64TrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,vr::ETrackedPropertyError*)override{return 0;}
   vr::HmdMatrix34_t GetMatrix34TrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,vr::ETrackedPropertyError*)override{return {};}
   uint32_t GetArrayTrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,vr::PropertyTypeTag_t,void*,uint32_t,vr::ETrackedPropertyError*)override{return 0;}
   uint32_t GetStringTrackedDeviceProperty(vr::TrackedDeviceIndex_t,vr::ETrackedDeviceProperty,char*,uint32_t,vr::ETrackedPropertyError*)override{return 0;}
   const char* GetPropErrorNameFromEnum(vr::ETrackedPropertyError)override{return "";}
   bool PollNextEvent(vr::VREvent_t*,uint32_t)override{return false;}
   bool PollNextEventWithPose(vr::ETrackingUniverseOrigin,vr::VREvent_t*,uint32_t,vr::TrackedDevicePose_t*)override{return false;}
   bool PollNextEventWithPoseAndOverlays(vr::ETrackingUniverseOrigin,vr::VREvent_t*,uint32_t,vr::TrackedDevicePose_t*,vr::VROverlayHandle_t*)override{return false;}
   const char* GetEventTypeNameFromEnum(vr::EVREventType)override{return "";}
   vr::HiddenAreaMesh_t GetHiddenAreaMesh(vr::EVREye,vr::EHiddenAreaMeshType)override{return {};}
   bool GetEyeTrackedFoveationCenter(vr::HmdVector2_t*,vr::HmdVector2_t*)override{return false;}
   bool GetEyeTrackedFoveationCenterForProjection(const vr::HmdMatrix44_t*,vr::HmdVector2_t*)override{return false;}
   bool GetControllerState(vr::TrackedDeviceIndex_t,vr::VRControllerState_t*,uint32_t)override{return false;}
   bool GetControllerStateWithPose(vr::ETrackingUniverseOrigin,vr::TrackedDeviceIndex_t,vr::VRControllerState_t*,uint32_t,vr::TrackedDevicePose_t*)override{return false;}
   void TriggerHapticPulse(vr::TrackedDeviceIndex_t,uint32_t,unsigned short)override{}
   const char* GetButtonIdNameFromEnum(vr::EVRButtonId)override{return "";}
   const char* GetControllerAxisTypeNameFromEnum(vr::EVRControllerAxisType)override{return "";}
   bool IsInputAvailable()override{return false;}
   bool IsSteamVRDrawingControllers()override{return false;}
   bool ShouldApplicationPause()override{return false;}
   bool ShouldApplicationReduceRenderingWork()override{return false;}
   vr::EVRFirmwareError PerformFirmwareUpdate(vr::TrackedDeviceIndex_t)override{return vr::VRFirmwareError_None;}
   void AcknowledgeQuit_Exiting()override{}
   uint32_t GetAppContainerFilePaths(char*,uint32_t)override{return 0;}
   const char* GetRuntimeVersion()override{return "";}
   vr::EVRInitError SetSDKVersion(uint32_t,uint32_t,uint32_t)override{return vr::VRInitError_None;}
  };
  struct FakeSettings:vr::IVRSettings{
   bool manual=false;float scale=1.f;
   FakeSettings(bool m,float s):manual(m),scale(s){}
   const char* GetSettingsErrorNameFromEnum(vr::EVRSettingsError)override{return "";}
   void SetBool(const char*,const char*,bool,vr::EVRSettingsError*)override{}
   void SetInt32(const char*,const char*,int32_t,vr::EVRSettingsError*)override{}
   void SetFloat(const char*,const char*,float,vr::EVRSettingsError*)override{}
   void SetString(const char*,const char*,const char*,vr::EVRSettingsError*)override{}
   bool GetBool(const char*,const char*,vr::EVRSettingsError* e)override{if(e)*e=vr::VRSettingsError_None;return manual;}
   int32_t GetInt32(const char*,const char*,vr::EVRSettingsError* e)override{if(e)*e=vr::VRSettingsError_None;return 0;}
   float GetFloat(const char*,const char*,vr::EVRSettingsError* e)override{if(e)*e=vr::VRSettingsError_None;return scale;}
   void GetString(const char*,const char*,char*,uint32_t,vr::EVRSettingsError* e)override{if(e)*e=vr::VRSettingsError_None;}
   void RemoveSection(const char*,vr::EVRSettingsError*)override{}
   void RemoveKeyInSection(const char*,const char*,vr::EVRSettingsError*)override{}
  };
  fps::ResolutionControl idx;
  expect(idx.panelW==2016&&idx.panelH==2240,"default panel size is Valve Index 2016x2240");
  FakeSys idxSys150(2469,2743);FakeSettings idxSet150(true,1.5f);
  idx.detectPanelSize(&idxSys150,&idxSet150);
  expect(idx.panelW==2016&&idx.panelH==2240,"Index at 150% manual SS recovers 2016x2240");
  expect(d2res::targetNative(4,idx.panelW,idx.panelH).eyeW==1008&&d2res::targetNative(4,idx.panelW,idx.panelH).eyeH==1120,"Index 2.0x target is 1008x1120");
  fps::ResolutionControl bsb;FakeSys bsbSys(2560,2560);FakeSettings bsbSet(true,1.0f);
  bsb.detectPanelSize(&bsbSys,&bsbSet);
  expect(bsb.panelW==2560&&bsb.panelH==2560,"Bigscreen Beyond detected as 2560x2560");
  auto bsbT=d2res::targetNative(4,bsb.panelW,bsb.panelH);
  expect(bsbT.eyeW==1280&&bsbT.eyeH==1280,"Bigscreen Beyond 2.0x target is 1280x1280");
  bsb.lever.nativeW=2560;bsb.lever.nativeH=2560;bsb.baseManual=false;
  expect(std::abs(bsb.effectiveBase()-1.0)<1e-6,"Bigscreen Beyond effectiveBase at 1.0x is 1.0");
  fps::ResolutionControl q3;FakeSys q3Sys(2064,2208);FakeSettings q3Set(false,1.5f);
  q3.detectPanelSize(&q3Sys,&q3Set);
  expect(q3.panelW==2064&&q3.panelH==2208,"Quest 3 detected as 2064x2208 (Auto ignores stale manual float)");
  auto q3T=d2res::targetNative(4,q3.panelW,q3.panelH);
  expect(q3T.eyeW==1032&&q3T.eyeH==1104,"Quest 3 2.0x target is 1032x1104");
 }
 printf(g_fail?"FAIL %d\n":"PASS launcher fps\n",g_fail);return g_fail?1:0;
}
