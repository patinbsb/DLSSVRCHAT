// DLSSFLOW4 GPU evaluation loop (included inside d2_entry.cpp anonymous namespace).
// Stripped of legacy A/B experiments: no contacts, no objectFlow/depthSearch, no sameTick,
// no alternateEyes, no firstTickClamp/firstTickFill, no shadow-mask repair.
// Keeps: D4N1 foveated+1x1-edge carrier, NGX M/L + fixed foveation + Sharper cubic + RCAS,
// ownBodyEye/ownBodyMotion, depth-disocclusion motionReject, ML suite, DLSS 5, Record/Clip, Debug overlays.
constexpr uint64_t kDefaultFreshMs=40;
constexpr double kFarShareForFlow=.5;
constexpr int kDefaultDensityPercent=100;
constexpr int kDefaultWarpFilter=6; // Sharper cubic
struct Presentation{double density;int filter;};
Presentation presentationFor(const Host& h,double){
 const double d=h.adaptiveDensity?double(std::clamp(h.adaptiveDensityCur,.40f,1.15f)):kDefaultDensityPercent*.01;
 return {d,h.warpFilter>=0?h.warpFilter:kDefaultWarpFilter};
}
constexpr float kOlderFrameWindowSeconds=.25f;
constexpr uint64_t kPartnerGraceMs=13;
constexpr uint64_t kStallMs=100;

int presetSetting(int value){return value==5||(value>=10&&value<=13)?value:0;}
#ifndef D2_BUILD_DEFAULTS
#define D2_BUILD_DEFAULTS ""
#endif
inline int buildDefault(const wchar_t* key,int fallback){return d2defaults::lookup(D2_BUILD_DEFAULTS,key,fallback);}
int presetFor(int setting,double ratio){if(setting)return setting;return ratio>=2.4?12:13;}

uint64_t preciseMilliseconds(){LARGE_INTEGER counter;static LARGE_INTEGER frequency=[](){LARGE_INTEGER value;QueryPerformanceFrequency(&value);return value;}();QueryPerformanceCounter(&counter);return uint64_t(counter.QuadPart/frequency.QuadPart)*1000+uint64_t(counter.QuadPart%frequency.QuadPart)*1000/frequency.QuadPart;}

int gpuEvaluate(Host& h,Slot& s,const VbDlssDesc& whole,int selected,char* msg,int size){
 VbDlssDesc d=whole;
 SavedState saved(h.context.Get());auto started=Steady::now();auto now=preciseMilliseconds();
 const std::wstring evidenceRoot=folder()+(offline()?L"\\replay":L"");
 const std::wstring sessionRoot=[&]{wchar_t p[MAX_PATH];if(offline()&&GetEnvironmentVariableW(L"D2_REPLAY_SESSIONS",p,MAX_PATH))return std::wstring(p);return evidenceRoot;}();
 if(!h.evidence){h.evidence=std::make_unique<d2evidence::Session>();h.evidence->start(sessionRoot,now);}
 h.evidence->poll(h.context.Get());
 auto& diag=h.evidence->stream(&s);

 struct TickScope{ID3D11DeviceContext* c=nullptr;Slot::TickTimer* t=nullptr;~TickScope(){if(t){c->End(t->end.Get());c->End(t->disjoint.Get());t->pending=true;}}} tickScope;
 {auto& t=s.tickTimer;
  if(t.pending){D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};UINT64 a=0,b=0;
   if(h.context->GetData(t.disjoint.Get(),&dj,sizeof(dj),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&h.context->GetData(t.begin.Get(),&a,sizeof(a),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&h.context->GetData(t.end.Get(),&b,sizeof(b),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK){
    t.pending=false;if(!dj.Disjoint&&dj.Frequency&&b>=a){s.tickGpuMs=double(b-a)*1000/double(dj.Frequency);s.tickGpuSum+=s.tickGpuMs;s.tickSamples++;}}}
  if(!t.pending&&now-s.tickAt>=250){
   if(!t.disjoint){D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};d.device->CreateQuery(&q,&t.disjoint);q.Query=D3D11_QUERY_TIMESTAMP;d.device->CreateQuery(&q,&t.begin);d.device->CreateQuery(&q,&t.end);}
   if(t.disjoint&&t.begin&&t.end){s.tickAt=now;h.context->Begin(t.disjoint.Get());h.context->End(t.begin.Get());tickScope.c=h.context.Get();tickScope.t=&t;}}}
 uint32_t drawFlags=tickScope.t?d2draw::Sampled:0;
 struct DrawScope{d2draw::Log& log;ID3D11DeviceContext* c;d2draw::Entry* e;const uint32_t& flags;~DrawScope(){if(e)log.finish(c,*e,flags);}} drawScope{h.drawLog,h.context.Get(),h.drawLog.begin(d.device,h.context.Get(),evidenceRoot,d.key,s.eye),drawFlags};
 auto& profiler=d2gpu::Profiler::get();{static const bool on=offline()&&GetEnvironmentVariableW(L"D2_PROFILE",nullptr,0);profiler.on=on;}profiler.begin(d.device,h.context.Get());
 struct ProfileScope{ID3D11DeviceContext* c;~ProfileScope(){
  static const char* const names[d2gpu::Profiler::N]={nullptr,"accept+ngx","snapshot","bootstrap","correct","validate","finalize","reconstruct","overlay","depthmask","erasefill","erasefinal","expanddepth","gate","warp","extra"};
  d2gpu::Profiler::get().end(c,names);}} profileScope{h.context.Get()};

 bool saveReport=h.reportPending;
 if(now-h.commandAt>=500){
  h.commandAt=now;auto ini=evidenceRoot+L"\\control.ini";
  if(offline()){wchar_t path[512];if(GetEnvironmentVariableW(L"D2_CONTROL_INI",path,512))ini=path;}
  WIN32_FILE_ATTRIBUTE_DATA fad{};
  const bool haveAttr=GetFileAttributesExW(ini.c_str(),GetFileExInfoStandard,&fad)!=0;
  const bool unchanged=h.iniParsed&&h.iniPathLast==ini&&h.iniHasFile==haveAttr&&(!haveAttr||(fad.ftLastWriteTime.dwLowDateTime==h.iniWriteTime.dwLowDateTime&&fad.ftLastWriteTime.dwHighDateTime==h.iniWriteTime.dwHighDateTime&&fad.nFileSizeLow==h.iniFileSize));
  if(!unchanged){
   h.iniParsed=true;h.iniPathLast=ini;h.iniHasFile=haveAttr;
   if(haveAttr){h.iniWriteTime=fad.ftLastWriteTime;h.iniFileSize=fad.nFileSizeLow;}else{h.iniWriteTime={};h.iniFileSize=0;}
   drawFlags|=d2draw::SettingsRead;
   wchar_t sectionText[4096];DWORD sectionLength=GetPrivateProfileSectionW(L"DLSSFLOW3",sectionText,4096,ini.c_str());
  auto setting=[&](const wchar_t* key,int fallback){size_t keyLength=wcslen(key);for(const wchar_t* line=sectionText;line<sectionText+sectionLength&&*line;line+=wcslen(line)+1){if(_wcsnicmp(line,key,keyLength))continue;const wchar_t* v=line+keyLength;while(*v==L' '||*v==L'\t')v++;if(*v!=L'=')continue;v++;while(*v==L' '||*v==L'\t')v++;return int(wcstol(v,nullptr,10));}return buildDefault(key,fallback);};
  {std::string phase;for(const wchar_t* line=sectionText;line<sectionText+sectionLength&&*line;line+=wcslen(line)+1){if(_wcsnicmp(line,L"suitePhase",10))continue;const wchar_t* v=line+10;while(*v==L' '||*v==L'\t')v++;if(*v!=L'=')continue;v++;while(*v==L' '||*v==L'\t')v++;for(;*v&&phase.size()<32;v++)phase+=(*v>32&&*v<127)?char(*v):'_';break;}
   h.evidence->setSuite(setting(L"leverEvent",0),phase,now);}
  auto test=setting(L"testSession",0);auto save=setting(L"saveReport",0);
  if(test&&test!=h.testCommand){
   h.testCommand=test;h.evidence->start(sessionRoot,now);
   for(auto& entry:slots){entry.second.cadence.clear();std::fill(std::begin(entry.second.outcomes),std::end(entry.second.outcomes),0);std::fill(std::begin(entry.second.presentationReasons),std::end(entry.second.presentationReasons),0);entry.second.heldPresented=0;entry.second.filledPresented=0;entry.second.depthPresented=0;entry.second.tickGpuSum=0;entry.second.tickSamples=0;entry.second.overlayPixels=0;entry.second.overlayFrames=0;entry.second.skippedDraws=0;entry.second.decodeSkippedDraws=0;}
  }
  if(save&&save!=h.saveCommand){h.saveCommand=save;saveReport=true;}
  h.freshMs=std::clamp<uint64_t>(setting(L"presentAgeMs",int(kDefaultFreshMs)),25,60);
  h.originGuard=std::clamp<int>(int(setting(L"originGuardCm",30)),2,40)*.01;
  h.dlssPreset=presetSetting(int(setting(L"dlssPreset",0)));
  h.overlay=true;h.uiDlss=true; // Always menus through DLSS (overlay=2)
  h.uiBiasSpeed=std::clamp(setting(L"uiBiasSpeed",25),0,1000)*.01f;
  h.supersampling=setting(L"supersampling",0)!=0;
  h.skipOlderDraws=true;h.autoExposure=true;h.floatOutput=true;
  h.logging=setting(L"logging",0)!=0;if(!h.logging)h.evidence->diagClear();
  h.rec.on=setting(L"record",0)!=0;h.rec.height=std::clamp(setting(L"recordHeight",1080),240,2048);
  h.drawLog.setting(setting(L"drawTiming",0),setting(L"drawTimingSeconds",10));
  if(offline()&&!h.drawLog.offlineTried){h.drawLog.offlineTried=true;wchar_t dt[16];if(GetEnvironmentVariableW(L"D2_DRAW_TIMING",dt,16)){h.drawLog.seconds=std::clamp(_wtoi(dt),1,60);h.drawLog.start();}}
  h.mirrorReproj=1;
  h.adaptiveFoveate=std::clamp(setting(L"adaptiveFoveate",0),0,1);
  h.adaptiveDensity=std::clamp(setting(L"adaptiveDensity",0),0,1);
  h.adaptiveTargetFps=std::clamp(setting(L"adaptiveTargetFps",80),45,144);
  h.debugOverlay=std::clamp(setting(L"debugOverlay",0),0,5);
  h.debugTiming=std::clamp(setting(L"debugTiming",0),0,1);
  h.motionBiasThreshold=20;h.motionBiasRamp=40;
  h.motionReject=0.25f;
  h.sharpen=std::clamp(setting(L"sharpen",65),0,100)*.01f;
  h.foveate=std::clamp(setting(L"foveate",65),0,95)*.01f;
  h.ownBodyMotion=1;
  h.ownBodyEye=3;
  h.uiGuard=true;
  h.ownBodySpeed=0.8f;
  h.gpu.sanitizeMask=false;
  h.gpu.eraseFill=true;
  h.gpu.decodeSkip=true;
  int filter=6;
  int quality=0;
  if(offline()){
   wchar_t text[16];
   if(GetEnvironmentVariableW(L"D2_DLSS_PRESET",text,16))h.dlssPreset=presetSetting(_wtoi(text));
   if(GetEnvironmentVariableW(L"D2_NO_OVERLAY",nullptr,0)){h.overlay=false;h.uiDlss=false;}
   if(GetEnvironmentVariableW(L"D2_RECORD",nullptr,0))h.rec.on=true;
   if(GetEnvironmentVariableW(L"D2_WARP_FILTER",text,16))filter=_wtoi(text);
   if(GetEnvironmentVariableW(L"D2_SUPERSAMPLING",text,16))h.supersampling=_wtoi(text)!=0;
   if(GetEnvironmentVariableW(L"D2_MIRROR_REPROJ",text,16))h.mirrorReproj=_wtoi(text)!=0?1:0;
   if(GetEnvironmentVariableW(L"D2_ADAPTIVE_FOVEATE",text,16))h.adaptiveFoveate=_wtoi(text)!=0?1:0;
   if(GetEnvironmentVariableW(L"D2_ADAPTIVE_DENSITY",text,16))h.adaptiveDensity=_wtoi(text)!=0?1:0;
   if(GetEnvironmentVariableW(L"D2_ADAPTIVE_TARGET_FPS",text,16))h.adaptiveTargetFps=std::clamp(_wtoi(text),45,144);
   if(GetEnvironmentVariableW(L"D2_DEBUG_OVERLAY",text,16))h.debugOverlay=std::clamp(_wtoi(text),0,5);
   if(GetEnvironmentVariableW(L"D2_DEBUG_TIMING",text,16))h.debugTiming=std::clamp(_wtoi(text),0,1);
   if(GetEnvironmentVariableW(L"D2_MOTION_REJECT",text,16)){float m=float(_wtof(text));if(std::isfinite(m))h.motionReject=std::clamp(m,0.f,1.f);}
   if(GetEnvironmentVariableW(L"D2_SHARPEN",text,16)){float st=float(_wtof(text));if(std::isfinite(st))h.sharpen=std::clamp(st,0.f,1.f);}
   if(GetEnvironmentVariableW(L"D2_ERASE_FILL",text,16))h.gpu.eraseFill=_wtoi(text)!=0;
   if(GetEnvironmentVariableW(L"D2_DECODE_SKIP",text,16))h.gpu.decodeSkip=_wtoi(text)!=0;
   if(GetEnvironmentVariableW(L"D2_FOVEATE",text,16))h.foveate=std::clamp(_wtoi(text),0,95)*.01f;
   if(GetEnvironmentVariableW(L"D2_OWN_BODY_MOTION",text,16))h.ownBodyMotion=std::clamp(_wtoi(text),0,2);
   if(GetEnvironmentVariableW(L"D2_OWN_BODY_EYE",text,16))h.ownBodyEye=std::clamp(_wtoi(text),0,3);
   if(GetEnvironmentVariableW(L"D2_UI_GUARD",text,16))h.uiGuard=_wtoi(text)!=0;
   if(GetEnvironmentVariableW(L"D2_DLSS_QUALITY",text,16))quality=_wtoi(text);
  }
  h.warpFilter=std::clamp(filter,0,6);
  h.dlssQuality=std::clamp(quality,0,6);
  h.gpu.overlay=h.overlay;
  h.gpu.depthFlip=setting(L"nativeDepthFlip",0)!=0?1:0;
  if(offline()&&GetEnvironmentVariableW(L"D2_NATIVE_DEPTH_FLIP",nullptr,0))h.gpu.depthFlip=1;
  h.pictureHintW=std::max(0,setting(L"pictureHintWidth",0));h.pictureHintH=std::max(0,setting(L"pictureHintHeight",0));
  h.unjitter=setting(L"unjitter",1)!=0&&!(offline()&&GetEnvironmentVariableW(L"D2_NO_UNJITTER",nullptr,0));
  h.unjitterOffset=std::clamp(setting(L"unjitterSlotOffset",0),-2,2);
  if(offline()){wchar_t text[32];if(GetEnvironmentVariableW(L"D2_PICTURE_HINT",text,32)&&swscanf_s(text,L"%dx%d",&h.pictureHintW,&h.pictureHintH)!=2)h.pictureHintW=h.pictureHintH=0;}
  }
 }

 const uint64_t kFreshMs=std::clamp<uint64_t>(std::max<uint64_t>(h.freshMs,uint64_t(s.frameIntervalMs*1.5+15.0)),h.freshMs,150);
 const uint64_t kEffStallMs=std::max<uint64_t>(kStallMs,kFreshMs+40);

 auto original=[&]{s.presentationReason=1;s.fallback++;raw(h,whole);};
 auto fallback=[&]{
  if(selected==0||s.carrierVersion!=7||!s.haveFallbackMap||s.fallbackGeneration!=s.generation){original();return;}
  s.presentationReason=1;s.fallback++;ComPtr<ID3D11Resource> r;d.source->GetResource(&r);ComPtr<ID3D11Texture2D> t;ck(r.As(&t),"Source is not a texture");D3D11_TEXTURE2D_DESC desc;t->GetDesc(&desc);
  Cb b{};b.out[0]=d.outX;b.out[1]=d.outY;b.out[2]=d.outW;b.out[3]=d.outH;b.src[0]=d.srcX;b.src[1]=d.srcY;b.src[2]=d.srcW;b.src[3]=d.srcH;b.sizes[0]=desc.Width;b.sizes[1]=desc.Height;b.sizes[2]=d.srcSlice;b.sizes[3]=d.proxySlice;b.flags[1]=d.xform;b.flags[2]=2;
  const auto& m=s.fallbackMap;b.matrix[0][0]=float(desc.Width);b.matrix[0][1]=float(desc.Height);b.matrix[0][2]=m[0];b.matrix[0][3]=m[1];b.matrix[1][0]=m[2];b.matrix[1][1]=m[3];b.matrix[1][2]=m[4];b.matrix[1][3]=m[5];b.matrix[2][0]=m[6];b.matrix[2][1]=m[7];b.matrix[2][2]=m[8];b.matrix[2][3]=1;
  dispatch(h,d.source,d.proxy,b);
 };
 auto record=[&](const d2gpu::Observation& q,uint32_t outcome){s.outcomes[outcome]++;uint32_t shown=q.result[201]?std::min<uint32_t>(q.result[200],4):255;if(shown<5)s.presentationReasons[shown]++;Slot::Cadence row{q.submitted,now,q.resourceIndex,d2::number(q.result[64+53]),d2::number(q.result[128+53]),q.result[201]&&q.referenceTick?d2::number(q.referenceSource[53]):0.f,outcome,shown};if(s.cadence.size()>=30000)s.cadence.pop_front();s.cadence.push_back(row);};
 auto reportStatus=[&](const char* message){
  s.lastStatusTick=preciseMilliseconds();if(now-h.statusAt<500&&!saveReport)return;h.statusAt=now;drawFlags|=d2draw::StatusWritten;std::ostringstream json;
  {VbStats total{};if(vb_stats(d.device,&total,0)==0){int n=total.gpuSamples-h.statsBase.gpuSamples;if(n>0){h.dlssGpuMs=(total.gpuDlssMs-h.statsBase.gpuDlssMs)/n;h.dlssPrepareMs=(total.gpuPrepareMs-h.statsBase.gpuPrepareMs)/n;h.dlssStoreMs=(total.gpuStoreMs-h.statsBase.gpuStoreMs)/n;h.dlssSamples=n;}h.statsBase=total;}}
  uint64_t evaluations=0,accepted=0;for(auto& entry:slots){evaluations+=entry.second.ngxCount;accepted+=entry.second.acceptedCount;}
  const Slot* latest[2]{};for(auto& item:slots){auto& v=item.second;if(v.eye>=0&&v.eye<2&&(!latest[v.eye]||v.lastStatusTick>latest[v.eye]->lastStatusTick))latest[v.eye]=&v;}
  auto reportNow=preciseMilliseconds();auto eyeState=[&](int eye){return !latest[eye]||reportNow-latest[eye]->lastStatusTick>1000?"Waiting":latest[eye]->presentationReason==0&&latest[eye]->havePacket?(selected==2?"DLSS":"Original"):"Original";};
  std::string safe;for(const char* c=message;*c;c++){if(*c=='"'||*c=='\\')safe+='\\';if((unsigned char)*c>=32)safe+=*c;}
  json<<"{\"schemaVersion\":3,\"protocol\":\"D4N1\",\"sessionId\":"<<h.evidence->id<<",\"testCommand\":"<<h.testCommand<<",\"saveCommand\":"<<h.saveCommand<<",\"bridgeRevision\":\"" D2_BRIDGE_REVISION "\",\"buildDefaults\":\"" D2_BUILD_DEFAULTS "\",\"recording\":"<<(h.rec.on?"true":"false")<<",\"recordFrames\":"<<h.rec.frames<<",\"recordDrops\":"<<h.rec.drops<<",\"recordWidth\":"<<h.rec.w<<",\"recordHeight\":"<<h.rec.h<<",\"dlssQuality\":"<<h.dlssQuality<<",\"presentAgeMs\":"<<kFreshMs<<",\"tick\":"<<GetTickCount64()<<",\"leftState\":\""<<eyeState(0)<<"\",\"rightState\":\""<<eyeState(1)<<"\",\"mode\":"<<selected<<",\"ngxEvaluations\":"<<evaluations<<",\"acceptedCallbacks\":"<<accepted<<",\"message\":\""<<safe<<"\",\"eye\":"<<(s.havePacket?s.eye:-1)<<",\"sourceWidth\":"<<s.sourceWidth<<",\"sourceHeight\":"<<s.sourceHeight<<",\"sourceFormat\":"<<s.sourceFormat<<",\"rejectionLatched\":"<<(s.rejectionLatched?"true":"false")<<",\"readAttempts\":"<<s.readAttempts<<",\"latchedBypasses\":"<<s.latchedBypasses<<",\"processMs\":"<<s.processMs<<",\"dlssPresetSetting\":"<<h.dlssPreset<<",\"driverPresetOverride\":\""<<(vb_preset_override()>0?std::string(1,char('A'+vb_preset_override()-1)):std::string())<<"\",\"unjitterEnabled\":"<<(h.unjitter?"true":"false")<<",\"unjitterActive\":"<<(h.uj.active?"true":"false")<<",\"unjitterSlot\":"<<h.uj.slot<<",\"unjitterPx\":"<<h.uj.px<<",\"unjitterPy\":"<<h.uj.py<<",\"unjitterDraws\":"<<h.unjittered<<",\"cantDegrees\":"<<h.cant.degrees<<",\"compositorTicks\":"<<link.ticks<<",\"dlssGpuMs\":"<<h.dlssGpuMs<<",\"dlssPrepareGpuMs\":"<<h.dlssPrepareMs<<",\"dlssStoreGpuMs\":"<<h.dlssStoreMs<<",\"dlssGpuSamples\":"<<h.dlssSamples<<",\"pictureCandidate\":["<<h.picture.current.w<<","<<h.picture.current.h<<"],\"pictureGood\":["<<h.picture.good.w<<","<<h.picture.good.h<<"],\"pictureHint\":["<<h.pictureHintW<<","<<h.pictureHintH<<"],\"pictureSearching\":"<<(h.picture.searching()?"true":"false")<<",\"pictureFailedCycles\":"<<h.picture.cycles<<",\"drawTiming\":"<<h.drawLog.summary
   <<",\"settings\":{\"warpFilter\":"<<presentationFor(h,1).filter<<",\"foveate\":"<<int(std::lround((h.adaptiveFoveate?h.adaptiveFoveaCur:h.foveate)*100))<<",\"ownBodyMotion\":"<<h.ownBodyMotion<<",\"ownBodyEye\":"<<h.ownBodyEye<<",\"motionReject\":"<<int(std::lround(h.motionReject*100))<<",\"eraseFill\":"<<(h.gpu.eraseFill?1:0)<<",\"decodeSkip\":"<<(h.gpu.decodeSkip?1:0)<<",\"mirrorReproj\":"<<h.mirrorReproj<<",\"adaptiveFoveate\":"<<h.adaptiveFoveate<<",\"adaptiveDensity\":"<<h.adaptiveDensity<<",\"adaptiveTargetFps\":"<<h.adaptiveTargetFps<<",\"density\":"<<int(std::lround(presentationFor(h,1).density*100))<<",\"debugOverlay\":"<<h.debugOverlay<<",\"debugTiming\":"<<h.debugTiming<<",\"logging\":"<<(h.logging?1:0)<<"}"
   <<",\"streams\":[";bool first=true;
  for(auto& entry:slots){auto& v=entry.second;if(!first)json<<",";first=false;
   json<<"{\"key\":"<<entry.first.second<<",\"statusAgeMs\":"<<(v.lastStatusTick&&reportNow>=v.lastStatusTick?reportNow-v.lastStatusTick:uint64_t(999999))<<",\"generation\":"<<v.generation<<",\"slice\":"<<v.sourceSlice<<",\"eye\":"<<v.eye<<",\"inputWidth\":"<<v.w<<",\"inputHeight\":"<<v.h<<",\"acceptedObservations\":"<<v.acceptedCount<<",\"evaluations\":"<<v.ngxCount<<",\"correctedBytes\":"<<v.correctedCount<<",\"rejected\":"<<v.rejectedCount<<",\"queueDrops\":"<<v.queueDrops<<",\"observationAgeMs\":"<<(v.havePacket?std::to_string(v.observationAge):"null")<<",\"presentedObservations\":"<<v.presented<<",\"fallbackObservations\":"<<v.fallback<<",\"presentationReason\":"<<v.presentationReason<<",\"decoderGpuMs\":"<<v.decoderGpuMs<<",\"gpuSamples\":"<<v.gpuSamples<<",\"processMs\":"<<v.processMs<<",\"carrierWireVersion\":"<<v.carrierVersionSeen<<",\"depthValid\":"<<(v.depthValid?"true":"false")<<",\"depthStep\":"<<v.depthStep<<",\"edgeBlocks\":"<<v.edgeBlocks<<",\"carrierClasses\":["<<v.carrierClasses[0]<<","<<v.carrierClasses[1]<<","<<v.carrierClasses[2]<<","<<v.carrierClasses[3]<<"]"<<",\"damagedSamples\":"<<v.damagedSamples<<",\"damagedFilled\":"<<v.damagedFilled<<",\"damagedClassCopy\":"<<v.damagedClassCopy<<",\"nativeFrames\":"<<v.nativeFrames<<",\"nativeSourceDepthFlag\":"<<d2::number(v.nativeDepthWord)<<",\"eyeDepthTexelWidth\":"<<d2::number(v.nativeDestDepthWord)<<",\"maskDeadFraction\":"<<v.maskDeadFraction<<",\"eyeWidth\":"<<v.sourceWidth<<",\"eyeHeight\":"<<v.sourceHeight<<",\"textureWidth\":"<<v.textureWidth<<",\"textureHeight\":"<<v.textureHeight<<",\"pictureVerified\":"<<(v.pictureVerified?"true":"false")<<",\"proxyWidth\":"<<v.proxyW<<",\"proxyHeight\":"<<v.proxyH<<",\"dlssWidth\":"<<v.dlssOutW<<",\"dlssHeight\":"<<v.dlssOutH<<",\"preset\":"<<v.presetUsed<<",\"tickGpuMs\":"<<v.tickGpuMs<<",\"tickGpuAvgMs\":"<<(v.tickSamples?v.tickGpuSum/double(v.tickSamples):0.)<<",\"tickGpuSamples\":"<<v.tickSamples<<",\"skippedOlderDraws\":"<<v.skippedDraws<<",\"decodeSkippedDraws\":"<<v.decodeSkippedDraws<<",\"newFrames\":"<<v.newFrames;
    if(v.d4x1Present)json<<",\"avatarScale\":"<<v.avatarScale;
    json<<","<<h.evidence->streamJson(&v,reportNow)<<"}";}
  json<<"]}";h.evidence->text(evidenceRoot+L"\\status",json.str());
  if(saveReport)h.reportPending=!h.evidence->text(sessionRoot+L"\\sessions\\"+std::to_wstring(h.evidence->id)+L"\\report",json.str());
 };
 auto say=[&](const char* text,bool evaluated=false){s.processMs=milliseconds(started);if(msg&&size>0)snprintf(msg,size,"%s",text);reportStatus(text);return 0;};

 if(captureRequested()){
  ComPtr<ID3D11Resource> rawResource;d.source->GetResource(&rawResource);ComPtr<ID3D11Texture2D> rawTexture;ck(rawResource.As(&rawTexture),"Manual snapshot texture");D3D11_TEXTURE2D_DESC captureDesc;rawTexture->GetDesc(&captureDesc);
  if(d.srcX<=captureDesc.Width&&d.srcY<=captureDesc.Height&&d.srcW<=captureDesc.Width-d.srcX&&d.srcH<=captureDesc.Height-d.srcY&&d.srcSlice<captureDesc.ArraySize){UINT mips=captureDesc.MipLevels;captureDesc.Width=d.srcW;captureDesc.Height=d.srcH;captureDesc.MipLevels=captureDesc.ArraySize=1;captureDesc.Usage=D3D11_USAGE_DEFAULT;captureDesc.BindFlags=captureDesc.MiscFlags=captureDesc.CPUAccessFlags=0;ComPtr<ID3D11Texture2D> manual;ck(d.device->CreateTexture2D(&captureDesc,nullptr,&manual),"Manual owned snapshot");D3D11_BOX box{d.srcX,d.srcY,0,d.srcX+d.srcW,d.srcY+d.srcH,1};h.context->CopySubresourceRegion(manual.Get(),0,0,0,0,rawTexture.Get(),D3D11CalcSubresource(0,d.srcSlice,mips),&box);h.evidence->request(d.device,h.context.Get(),manual.Get(),d.key,s.eye,now,"manual",d.srcSlice);}
 }

 s.textureWidth=whole.srcW;s.textureHeight=whole.srcH;
 if(selected!=0&&whole.srcX==0&&whole.srcY==0&&whole.outX==0&&whole.outY==0){
  auto p=h.picture.step(now,whole.srcW,whole.srcH,UINT(h.pictureHintW),UINT(h.pictureHintH));
  if(p.w&&p.h&&(p.w<whole.srcW||p.h<whole.srcH)){d.srcW=p.w;d.srcH=p.h;d.outW=UINT(std::lround(double(p.w)*whole.outW/whole.srcW));d.outH=UINT(std::lround(double(p.h)*whole.outH/whole.srcH));}
 }
 s.pictureVerified=h.picture.verified(now)&&d.srcW==h.picture.good.w&&d.srcH==h.picture.good.h;
 s.sourceWidth=d.srcW;s.sourceHeight=d.srcH;s.proxyW=d.outW;s.proxyH=d.outH;

 h.uj.active=false;
 {int64_t slot=0;
  if(h.unjitter&&selected!=0&&s.eye>=0&&s.eye<2&&h.haveEye[s.eye]){
   link.ready(d2jQpcSeconds());double px=0,py=0;D2JAngles angles{};
   if(link.jitter(h.unjitterOffset,px,py,angles,slot)){try{
    auto u=d2u::homography(h.eyePacket[s.eye],int(d.outW),int(d.outH),h.cant.eye[s.eye],px,py,angles.x,angles.y);if(s.physFlip)u=d2u::flipRows(u,int(d.outH));
    for(int r=0;r<3;r++)for(int k=0;k<3;k++)h.uj.m[r][k]=float(u.at(r,k));h.uj.m[2][3]=1;h.uj.active=true;h.uj.slot=slot;h.uj.px=float(px);h.uj.py=float(py);h.unjittered++;}catch(...){}}}
  link.report(h.uj.active,slot);}

 if(selected!=s.gpuMode){s.generation++;s.havePacket=s.historyValid=false;s.lastFreshTick=0;s.rejectionLatched=false;s.rejection.clear();s.gpuMode=selected;h.eyeReady[0]=h.eyeReady[1]=0;if(s.active)vb_release(d.device,d.key);s.active=false;if(selected==0)link.clearPictures();}
 if(selected==0){original();return say("Original; processing idle");}
 if(s.rejectionLatched){s.latchedBypasses++;original();return say(s.rejection.c_str());}
 if(d.srcW>4096||d.srcH>4096||uint64_t(d.srcW)*d.srcH>uint64_t(4096)*4096){original();return say("Eye size outside supported allocation limit; Original preserved");}
 h.gpu.init(d.device);
 if(!h.present)ck(d.device->CreateComputeShader(g_d2_present,sizeof(g_d2_present),nullptr,&h.present),"Presentation shader");
 if(!s.previousGpu.resource){s.previousGpu=d2gpu::buffer(d.device,88);s.presentationGpu=d2gpu::buffer(d.device,32);}
 if(!h.pairGpu.resource){uint32_t pair[16];std::fill(std::begin(pair),std::end(pair),0xffffffffu);pair[0]=pair[8]=0;h.pairGpu=d2gpu::buffer(d.device,16,pair);}
 ComPtr<ID3D11Resource> resource;d.source->GetResource(&resource);ComPtr<ID3D11Texture2D> source;ck(resource.As(&source),"Source texture");D3D11_TEXTURE2D_DESC td{};source->GetDesc(&td);
 if(td.Format!=DXGI_FORMAT_R8G8B8A8_UNORM&&td.Format!=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB&&td.Format!=DXGI_FORMAT_R8G8B8A8_TYPELESS)throw std::runtime_error("Unsupported eye texture format");
 if(d.srcW<256||d.srcH<256||d.srcSlice>=td.ArraySize||d.srcX>td.Width||d.srcY>td.Height||d.srcW>td.Width-d.srcX||d.srcH>td.Height-d.srcY)throw std::runtime_error("Eye rectangle outside texture");
 D3D11_SHADER_RESOURCE_VIEW_DESC sourceView{};d.source->GetDesc(&sourceView);
 std::array<uint32_t,17> signature{{td.Width,td.Height,uint32_t(td.Format),d.srcSlice,d.srcX,d.srcY,d.srcW,d.srcH,d.outX,d.outY,d.outW,d.outH,td.MipLevels,td.SampleDesc.Count,td.SampleDesc.Quality,uint32_t(sourceView.Format),uint32_t(sourceView.ViewDimension)}};
 if(s.sourceIdentity&&s.sourceIdentity.Get()!=resource.Get())s.resourceRotations++;
 s.sourceIdentity=resource;
 if(s.sourceSignature!=signature){
  // (dlssflow4-4: a picture-search candidate changes only the picture rectangle (signature words 6, 7, 10, 11). The NGX
  // feature is then kept: the history still resets (generation, historyValid, active), and the reset path re-creates the
  // feature only if the decoded size differs. Releasing it on every candidate made each search re-create NGX on return.)
  bool rectOnly=s.sourceSignature[0]!=0;for(size_t k=0;k<signature.size();k++)if(k!=6&&k!=7&&k!=10&&k!=11&&s.sourceSignature[k]!=signature[k])rectOnly=false;
  s.sourceSignature=signature;s.sourceSlice=d.srcSlice;s.generation++;s.havePacket=s.historyValid=false;s.lastFreshTick=0;if(s.active&&!rectOnly)vb_release(d.device,d.key);s.active=false;h.eyeReady[0]=h.eyeReady[1]=0;}
 s.sourceWidth=d.srcW;s.sourceHeight=d.srcH;s.sourceFormat=td.Format;s.probeRead=false;

 ComPtr<ID3D11Resource> proxyResource;d.proxy->GetResource(&proxyResource);
 if(s.warpedGeneration!=s.generation){s.warpedGeneration=s.generation;s.warpedProxies.clear();}
 const bool proxyWarped=std::find(s.warpedProxies.begin(),s.warpedProxies.end(),proxyResource.Get())!=s.warpedProxies.end();
 const uint32_t skipAllowed=h.skipOlderDraws&&proxyWarped?1:0;

 auto submitDecode=[&](d2gpu::Observation& o){
  bool measureGpu=now-s.gpuSampleAt>=250;if(measureGpu)s.gpuSampleAt=now;
  D3D11_BOX eyeBox{d.srcX,d.srcY,0,d.srcX+d.srcW,d.srcY+d.srcH,1};
  s.readAttempts++;drawFlags|=d2draw::Submitted|(skipAllowed?d2draw::SkipAllowed:0u);
  h.gpu.submit(o,source.Get(),D3D11CalcSubresource(0,d.srcSlice,td.MipLevels),eyeBox,offline(),s.generation,now,s.lastFreshTick&&s.colorView?s.colorView.Get():nullptr,s.lastFreshTick?s.fullW:0,s.lastFreshTick?s.fullH-128:0,s.acceptedSequence,measureGpu,s.presentationGpu.uav.Get(),skipAllowed,uint32_t(s.generation));
  o.sourceSlice=d.srcSlice;
  auto found=std::find(s.resourceIds.begin(),s.resourceIds.end(),resource.Get());
  if(found==s.resourceIds.end()&&s.resourceIds.size()<63){s.resourceIds.push_back(resource.Get());found=s.resourceIds.end()-1;}
  o.resourceIndex=found==s.resourceIds.end()?63:uint32_t(found-s.resourceIds.begin());
 };

 d2gpu::Observation* ready=nullptr;
 for(auto& q:s.observations)if(q.pending&&!(offline()&&GetEnvironmentVariableW(L"D2_DELAY_READ",nullptr,0))&&h.gpu.poll(q)){
  if(q.timed&&q.gpuMs>0){s.decoderGpuMs=q.gpuMs;s.gpuSamples++;}
  diag.codes[std::min<uint32_t>(q.result[192],7)]++;
  diag.corrected+=q.result[193];
  if(q.result[228])s.skippedDraws++;
  if(q.result[229])s.decodeSkippedDraws++;
  if(q.generation!=s.generation){record(q,6);s.generationDrops++;s.lastDiscardGeneration=q.generation;q.complete=false;continue;}
  if(q.result[200]){s.fallback++;s.presentationReason=q.result[200];if(s.lastPresentationTick&&q.submitted>=s.lastPresentationTick)s.fallbackObservationMs+=q.submitted-s.lastPresentationTick;}
  if(q.result[201]){s.lastPresentationTick=q.submitted;if(q.result[200]==0){s.presented++;s.presentationReason=0;if(q.result[205])s.heldPresented++;if(q.result[207])s.filledPresented++;if(s.referenceDepth[3])s.depthPresented++;}}
  if(q.result[192]){
   if(q.result[192]==3)h.picture.suggest(now,q.width,q.height,q.result[16],q.result[17]);
   bool held=q.result[192]==4&&q.result[204]!=0;record(q,held?10:2);s.rejectedCount++;
   // (dlssflow4-4: a held frame's eye packet passed its hash at this candidate's size, so the picture is still found. Without
   // this, 250 ms of image damage (heavy worlds: 120 held decodes per 500 ms in diag-log-2.csv before most search starts)
   // started a picture search, DLSS fell back to Original and the launcher's lever saw the picture unverified.)
   if(held)h.picture.decoded(now,q.width,q.height,q.result[181]);
   if(q.result[192]==3||q.result[192]==4){for(int k=0;k<4;k++)if(q.result[k<3?196+k:203])diag.damage[k]++;diag.failCode=q.result[192];diag.failW=q.width;diag.failH=q.height;diag.headerW=q.result[16];diag.headerH=q.result[17];}
   s.rejection=q.result[192]==6?"Legacy D3N1 avatar detected; switch to your DLSSVRCHAT (D4N1) avatar":(held?"Image damaged; metadata verified; last DLSS output held":"Waiting for D4N1 avatar carrier; Original preserved");
   q.complete=false;continue;
  }
  h.picture.decoded(now,q.width,q.height,q.result[181]);diag.haveStamped=true;diag.stamped=d2::number(q.result[181]);
  if(now-q.submitted>kFreshMs){record(q,5);s.queueDrops++;s.expiredObservations++;s.rejection="Observation expired before validation";q.complete=false;continue;}
  float time=d2::number(q.result[64+53]),readyTime=ready?d2::number(ready->result[64+53]):0.f;
  if(!ready||time>readyTime||(time==readyTime&&q.submitted<ready->submitted)){if(ready){ready->complete=false;record(*ready,8);}ready=&q;}
  else{q.complete=false;record(q,8);}
 }

 // (dlssflow4-4: the diag-log-2.csv line every 500 ms per stream, restored from DLSSFLOW3 without the alpha-statistics readback
 // (those columns stay 0). It is the trace that showed what starts a picture search: held decodes (code 4) before most of them.)
 if(h.logging&&now-diag.lineAt>=500){diag.lineAt=now;
  auto delta=[](uint64_t current,uint64_t& previous){uint64_t v=current>=previous?current-previous:current;previous=current;return (unsigned long long)v;};
  SYSTEMTIME local;GetLocalTime(&local);char line[1100];
  int n=snprintf(line,sizeof line,"%04d-%02d-%02dT%02d:%02d:%02d.%03d,%llu,%llu,%d,%d,%s,%llu,%u,%u,%u,%u,%u,%u,%d,%d,%d,%u,%d,%.6f",local.wYear,local.wMonth,local.wDay,local.wHour,local.wMinute,local.wSecond,local.wMilliseconds,(unsigned long long)GetTickCount64(),(unsigned long long)d.key,s.eye,selected,h.evidence->suitePhase.c_str(),(unsigned long long)h.evidence->leverCounter,s.textureWidth,s.textureHeight,h.picture.current.w,h.picture.current.h,h.picture.good.w,h.picture.good.h,h.pictureHintW,h.pictureHintH,h.picture.searching()?1:0,int(h.picture.cycles),s.pictureVerified?1:0,diag.haveStamped?double(diag.stamped):-1.0);
  for(int k=0;k<12&&n>0&&n<int(sizeof line);k++)n+=snprintf(line+n,sizeof line-n,",%llu",delta(s.outcomes[k],diag.prevOutcomes[k]));
  for(int k=0;k<8&&n>0&&n<int(sizeof line);k++)n+=snprintf(line+n,sizeof line-n,",%llu",delta(diag.codes[k],diag.prevCodes[k]));
  std::string failTail;{char tail[160];int m=0;for(int k=0;k<4&&m>=0&&m<int(sizeof tail);k++)m+=snprintf(tail+m,sizeof tail-m,",%llu",delta(diag.damage[k],diag.prevDamage[k]));if(m>=0&&m<int(sizeof tail))m+=snprintf(tail+m,sizeof tail-m,",%llu,%u,%u,%u,%u,%u",delta(diag.corrected,diag.prevCorrected),diag.failCode,diag.failW,diag.failH,diag.headerW,diag.headerH);if(m>0&&m<int(sizeof tail))failTail.assign(tail,size_t(m));}
  if(n>0&&n<int(sizeof line))n+=snprintf(line+n,sizeof line-n,",0,0,0,0,0,0,-1,%llu,%.3f,%u,%u\n",(unsigned long long)s.ngxCount,s.tickGpuMs,s.dlssOutW,s.dlssOutH);
  if(n>0&&n<int(sizeof line)){std::string out(line,size_t(n));if(!out.empty()&&out.back()=='\n')out.pop_back();h.evidence->diagAppend(out+failTail+"\n");}}

 bool evaluated=false;
 if(ready){
  drawFlags|=d2draw::Accepted;
  auto& q=*ready;d2::Carrier c;c.eye=q.result[3];c.w=c.cw=q.result[4];c.h=q.result[5];c.ch=q.result[9];c.y=128;c.flipped=q.result[195]!=0;
  d2::Words a{},b{};memcpy(a.data(),q.result.data()+64,256);memcpy(b.data(),q.result.data()+128,256);c.destination=d2::packet(b);
  s.maskDeadFraction=double(q.result[211])/std::max(1.0,double(q.result[8])*double(q.result[9]));
  s.carrierVersionSeen=q.result[232];
  for(int k=0;k<4;k++)s.carrierClasses[k]=q.result[234+k];
  s.d4x1Present=q.result[238]!=0;
  s.avatarScale=s.d4x1Present?d2::number(q.result[239]):1.f;
  s.edgeBlocks=q.result[243];s.damagedSamples=q.result[244];s.damagedFilled=q.result[245];s.damagedClassCopy=q.result[246];
  s.depthFarShare=q.result[230]?double(q.result[231])/double(q.result[230]):0;
  {const int ew=int(q.result[16]),eh=int(q.result[17]);if(c.destination.time!=s.nativeTime){s.nativeTime=c.destination.time;s.nativeFrames++;}
   auto ns=d2n::source(a,c.destination,ew,eh);a=ns.words;s.nativeJitterX=ns.jitterX;s.nativeJitterY=ns.jitterY;s.nativeDepthWord=a[59];s.nativeDestDepthWord=b[59];}
  c.source=d2::packet(a);
  const int roiX=0,roiY=0,roiW=c.cw,roiH=c.ch;
  // Update adaptive density / foveation before computing outW / outH so both eyes see the updated step without a 1-frame lag.
  const double targetMs=1000.0/double(std::clamp(h.adaptiveTargetFps,45,144));
  const double downMs=targetMs*1.10,upMs=targetMs*0.94;
  if(selected==2){
   if(h.adaptiveFoveate){
    if(h.adaptiveFoveaAt==0){h.adaptiveFoveaCur=h.foveate>0?std::clamp(std::round(h.foveate*20.f)/20.f,.50f,.80f):.65f;h.adaptiveFoveaAt=now;}
    const double dtStep=double(now-h.adaptiveFoveaAt);
    if(s.frameIntervalMs>downMs&&dtStep>=2000.0){h.adaptiveFoveaCur=std::max(.50f,std::round((h.adaptiveFoveaCur-.05f)*20.f)/20.f);h.adaptiveFoveaAt=now;}
    else if(s.frameIntervalMs<upMs&&(h.dlssGpuMs<=0||h.dlssGpuMs<targetMs*0.30)&&dtStep>=4000.0){h.adaptiveFoveaCur=std::min(.80f,std::round((h.adaptiveFoveaCur+.05f)*20.f)/20.f);h.adaptiveFoveaAt=now;}
   }else{h.adaptiveFoveaAt=0;}
   if(h.adaptiveDensity){
    if(h.adaptiveDensityAt==0){h.adaptiveDensityCur=1.f;h.adaptiveDensityAt=now;}
    const double dtStep=double(now-h.adaptiveDensityAt);
    if(s.frameIntervalMs>downMs&&dtStep>=2000.0){h.adaptiveDensityCur=std::max(.40f,std::round((h.adaptiveDensityCur-.05f)*20.f)/20.f);h.adaptiveDensityAt=now;}
    else if(s.frameIntervalMs<upMs&&(h.dlssGpuMs<=0||h.dlssGpuMs<targetMs*0.30)&&dtStep>=4000.0){h.adaptiveDensityCur=std::min(1.15f,std::round((h.adaptiveDensityCur+.05f)*20.f)/20.f);h.adaptiveDensityAt=now;}
   }else{h.adaptiveDensityCur=1.f;h.adaptiveDensityAt=0;}
  }
  UINT outW=d.outW,outH=d.outH;
  {double sx=c.source.projection[0]*c.w*.5,sy=std::abs(c.source.projection[5])*c.h*.5,ex=c.destination.projection[0]*d.outW*.5,ey=std::abs(c.destination.projection[5])*d.outH*.5;
   const bool sized=sx>0&&sy>0&&ex>0&&ey>0;const auto p=presentationFor(h,sized?std::min(ex/sx,ey/sy):1);
   if(sized){outW=UINT(std::clamp<double>(std::round(roiW*ex/sx*p.density/2)*2,roiW,4096));outH=UINT(std::clamp<double>(std::round(roiH*ey/sy*p.density/2)*2,roiH,4096));}
   s.outputDensity=sized?p.density:1;s.outputFilter=p.filter;}

  if(s.lastFreshTick&&now-s.lastFreshTick<250&&c.source.time<s.previous.time&&c.source.time>s.previous.time-kOlderFrameWindowSeconds){record(q,11);q.complete=false;}
  else{
   s.originError=0;for(int n=40;n<43;n++){double delta=d2::number(a[n])-d2::number(b[n]);s.originError+=delta*delta;}s.originError=std::sqrt(s.originError);
   const bool noDepth=offline()&&GetEnvironmentVariableW(L"D2_NO_DEPTH_REPROJECTION",nullptr,0);
   const double originLimit=!noDepth&&d2::number(a[59])==float(c.w)?h.originGuard:.02;
   d2::M3 mapping{};s.coverageMargin=1e9;double centreMargin=-1000000;
   try{mapping=d2::mapping(c.destination,c.source,d.outW,d.outH,0,c.w,c.h,c.y,true,false);for(double y:{.5,d.outH*.5,d.outH-.5})for(double x:{.5,d.outW*.5,d.outW-.5}){auto p=d2::project(mapping,x,y);double m=std::min({p[0]-roiX-.5,p[1]-roiY-.5,roiX+roiW-.5-p[0],roiY+roiH-.5-p[1]});s.coverageMargin=std::min(s.coverageMargin,m);if(x==d.outW*.5&&y==d.outH*.5)centreMargin=m;}}catch(...){s.coverageMargin=-1000000;}
   bool coverageFailed=s.coverageMargin<=-1000000||centreMargin<2;
   if(s.originError>originLimit||coverageFailed){record(q,s.originError>originLimit?3:4);s.rejectedCount++;s.havePacket=false;h.eyeReady[0]=h.eyeReady[1]=0;s.rejection=s.originError>originLimit?"Eye origins differ past origin guard":"Camera coverage insufficient";}
   else{
    bool reset=d.reset||!s.active||!s.historyValid||s.lastMode!=selected||s.w!=roiW||s.h!=roiH||s.ow!=int(outW)||s.oh!=int(outH)||s.eye!=c.eye||s.floatOutput!=h.floatOutput||s.maskSanitized!=q.maskSanitized;
    if(s.historyValid){float elapsed=c.source.time-s.previous.time;if(elapsed<0||elapsed>.1f)reset=true;double alignment=0;for(int r=0;r<3;r++)for(int col=0;col<3;col++)alignment+=c.source.view[r*4+col]*s.previous.view[r*4+col];if(alignment<2.96)reset=true;}
    uint32_t imageHash=q.result[199];bool imageEqual=q.comparisonSequence==s.acceptedSequence&&q.result[202]==0;bool same=s.lastFreshTick&&s.last==a&&imageEqual;if(s.lastFreshTick&&s.last==a&&!imageEqual)reset=true;
    if(!same){
     if(s.lastFreshTick&&q.submitted>s.lastFreshTick){const double dt=std::clamp(double(q.submitted-s.lastFreshTick),8.0,120.0);s.frameIntervalMs=s.frameIntervalMs*0.75+dt*0.25;}
     s.lastFreshTick=q.submitted;s.newFrames++;
    }else if(now-s.lastFreshTick>kEffStallMs){s.havePacket=false;reset=true;h.eyeReady[0]=h.eyeReady[1]=0;s.rejection="Source stopped advancing past stall limit";}
    if(same&&s.havePacket&&now-s.lastFreshTick>kFreshMs&&now-s.lastFreshTick<=kEffStallMs){h.eyeReady[c.eye]=now;s.stallSeenTick=q.submitted;}
    if(!same)s.stallSeenTick=0;
    uint32_t outcome=same?(now-s.lastFreshTick>kFreshMs?9:1):0;

    if(!same||now-s.lastFreshTick<=kFreshMs){
     if(reset){if(!s.color||s.w!=roiW||s.h!=roiH||s.ow!=int(outW)||s.oh!=int(outH)||s.eye!=c.eye||s.floatOutput!=h.floatOutput){vb_release(d.device,d.key);auto cropped=c;cropped.cw=roiW;cropped.ch=roiH;VbDlssDesc sized=d;sized.outW=outW;sized.outH=outH;resources(h,s,sized,cropped);}s.havePacket=false;}
     if(!same||reset){
      D3D11_BOX crop{UINT(roiX),UINT(roiY),0,UINT(roiX+roiW),UINT(roiY+roiH),1};
      h.context->CopySubresourceRegion(s.color.Get(),0,0,0,0,q.color.Get(),0,&crop);
      s.colorVersion++;
     }

     if(selected==2&&(!same||reset)){
      VbDlssDesc next{};next.size=sizeof(next);next.device=d.device;next.key=d.key;next.source=s.colorView.Get();next.flow=s.flowView.Get();next.ctrl=s.ctrlView.Get();next.proxy=s.resultUav.Get();next.srcW=roiW;next.srcH=roiH;next.outW=outW;next.outH=outH;next.flowW=next.flowH=1;next.reset=reset;next.force=2;next.depth=1;next.preset=uint32_t(presetFor(h.dlssPreset,double(outW)/std::max(roiW,1)));next.motion=4;next.maxGapMs=100;next.timed=1;s.presetUsed=int(next.preset);s.dlssOutW=outW;s.dlssOutH=outH;
      next.xform=0;
      auto motion=reset?d2::M3{{1,0,0,0,1,0,0,0,1}}:d2::mapping(c.source,s.previous,c.w,c.h,c.y,c.w,c.h,c.y,true);for(int n=0;n<9;n++)next.homography[n]=float(motion.a[n]);
      next.sharpen=h.sharpen;next.quality=h.dlssQuality;
      auto measured=d2::dlssJitter(c.source,c.w,c.h);next.jitter[0]=float(measured[0]);next.jitter[1]=float(measured[1]);

      VbDepthMotion depthMotion{};std::array<double,3> shift{{0,0,0}};
      depthMotion.fillInvalidDepth=q.maskSanitized;
      depthMotion.autoExposure=h.autoExposure;
      depthMotion.floatOutput=h.floatOutput;
      const float effFoveate=h.adaptiveFoveate?h.adaptiveFoveaCur:h.foveate;
      depthMotion.foveate=effFoveate;depthMotion.ownBodyMotion=h.ownBodyMotion;depthMotion.foveaMargin=h.foveaMargin;depthMotion.foveaBand=h.foveaBand;depthMotion.foveaJitter[0]=h.foveaJitter[0];depthMotion.foveaJitter[1]=h.foveaJitter[1];
      depthMotion.mirrorReproj=h.mirrorReproj!=0;
      depthMotion.motionBias=0.f;depthMotion.motionBiasThreshold=h.motionBiasThreshold*.001f;depthMotion.motionBiasRamp=h.motionBiasRamp*.001f;depthMotion.movingSharpen=0.f;depthMotion.motionReject=h.motionReject;
      s.depthValid=d2::number(c.source.words[59])==float(c.w);s.depthStep=int(q.result[19]);s.motionMode=next.motion;
      if(!reset){d2::M3 G;d2::cameraMotion(c.source,s.previous,c.w,c.h,c.y,G,shift);for(int n=0;n<9;n++)next.homography[n]=float(G.a[n]);}
      if(h.ownBodyMotion==1||h.uiDlss){
       double speed=0;
       if(!reset){const auto centre=[](const d2::Packet& k){std::array<double,3> o{};for(int r=0;r<3;r++)for(int j=0;j<3;j++)o[r]-=k.view[j*4+r]*k.view[j*4+3];return o;};const auto a0=centre(c.source),b0=centre(s.previous);const double dt=std::abs(double(c.source.time)-double(s.previous.time));if(dt>1e-4)speed=std::sqrt((a0[0]-b0[0])*(a0[0]-b0[0])+(a0[1]-b0[1])*(a0[1]-b0[1])+(a0[2]-b0[2])*(a0[2]-b0[2]))/dt;}
       if(h.ownBodyMotion==1&&speed<h.ownBodySpeed)depthMotion.ownBodyMotion=0;
       s.ownBodySpeed=float(speed);
       if(h.uiDlss)depthMotion.uiBias=float(std::clamp(speed/std::max(double(h.uiBiasSpeed),1e-3),0.,1.));
      }
      if(h.uiDlss&&h.overlay&&q.result[209]>0&&q.overlayView){depthMotion.uiMask=q.overlayView.Get();depthMotion.uiRect[0]=q.result[10];depthMotion.uiRect[1]=q.result[18];depthMotion.uiRect[2]=q.result[195];depthMotion.uiRect[3]=q.result[17];depthMotion.uiBias=std::max(0.35f,depthMotion.uiBias);}
      depthMotion.depthSource=s.depthValid?q.depthView.Get():nullptr;depthMotion.depthStep=q.result[19];depthMotion.depthW=q.result[34];depthMotion.depthH=q.result[35];
      for(int n=0;n<3;n++)depthMotion.translation[n]=float(shift[n]);
      depthMotion.depthNear=d2::number(c.source.words[45])>0?d2::number(c.source.words[45]):.05f;
      if(s.depthValid)s.depthFrames++;

      if(std::abs(next.jitter[0])>.51f||std::abs(next.jitter[1])>.51f){record(q,7);s.rejectedCount++;s.havePacket=s.historyValid=false;h.eyeReady[0]=h.eyeReady[1]=0;q.complete=false;original();return say("Source jitter outside lattice; Original preserved");}
      char detail[256]{};int rc=vb_eval_depth(&next,&depthMotion,detail,sizeof(detail));
      if(rc<0){if(vb_state(d.device)!=0)throw std::runtime_error(detail);record(q,outcome);q.complete=false;original();return say("NGX initialization pending; Original preserved");}
      evaluated=true;d2gpu::Profiler::get().fresh=true;s.ngxCount++;drawFlags|=d2draw::Ngx;
     }

     {d2::M3 toEye{{1,0,double(d.srcX+q.result[10]),0,1,double(d.srcY+q.result[18]),0,0,1}};auto m=d2::multiply(toEye,mapping);for(int n=0;n<9;n++)s.fallbackMap[n]=float(m.a[n]);s.haveFallbackMap=q.result[195]==0;s.fallbackGeneration=s.generation;s.referenceDestinationTime=q.result[181];}
     {UINT cw=q.result[8],ch=q.result[9],ox=q.result[10],oy=q.result[18];s.carrierRect[0]=d.srcX+ox;s.carrierRect[1]=d.srcY+(q.result[195]?(d.srcH>oy+ch?d.srcH-oy-ch:0):oy);s.carrierRect[2]=cw;s.carrierRect[3]=ch;
      s.referenceDepth[3]=0;
      if(s.depthValid&&q.depth){
       D3D11_TEXTURE2D_DESC decoded;q.depth->GetDesc(&decoded);D3D11_TEXTURE2D_DESC held{};if(s.depthCopy)s.depthCopy->GetDesc(&held);
       const bool needDepthAlloc=!s.depthCopy||held.Width!=decoded.Width||held.Height!=decoded.Height;
       if(needDepthAlloc)texture(h,decoded.Width,decoded.Height,DXGI_FORMAT_R32_FLOAT,s.depthCopy,s.depthCopyView);
       if(!same||reset||needDepthAlloc)h.context->CopyResource(s.depthCopy.Get(),q.depth.Get());
       // Full-res D4N1 depth (gridStep=1 in bits 0..7) with fast march density (marchStep=3 in bits 8..15).
       s.referenceDepth[0]=1u|(3u<<8);s.referenceDepth[1]=q.result[34];s.referenceDepth[2]=q.result[35];
       s.referenceDepth[3]=offline()&&GetEnvironmentVariableW(L"D2_NO_DEPTH_REPROJECTION",nullptr,0)?0u:1u;
      }
      if(h.overlay&&q.overlay){
       D3D11_TEXTURE2D_DESC od;q.overlay->GetDesc(&od);D3D11_TEXTURE2D_DESC ho{};if(s.overlayCopy)s.overlayCopy->GetDesc(&ho);
       const bool needOvAlloc=!s.overlayCopy||ho.Width!=od.Width||ho.Height!=od.Height;
       if(needOvAlloc)texture(h,od.Width,od.Height,DXGI_FORMAT_R8_UNORM,s.overlayCopy,s.overlayCopyView);
       if(!same||reset||needOvAlloc)h.context->CopyResource(s.overlayCopy.Get(),q.overlay.Get());
      }}
     s.carrierVersion=7;s.acceptedCount++;if(!same)s.acceptedSequence++;s.cropX=roiX;s.cropY=roiY;s.fullW=c.w;s.fullH=c.h;s.eye=c.eye;s.correctedCount+=q.result[193];s.submitted=q.submitted;s.active=true;s.havePacket=s.historyValid=true;s.previous=c.source;s.lastAcceptedDest=c.destination;s.last=a;s.lastMode=selected;s.imageHash=imageHash;s.rejection.clear();if(now-s.lastFreshTick<=kFreshMs)h.eyeReady[c.eye]=now;
     h.eyePacket[c.eye]=c.destination;h.haveEye[c.eye]=true;h.eyeSlot[c.eye]=&s;s.physFlip=q.result[195]!=0;s.maskSanitized=q.maskSanitized;
     link.picture(c.eye,c.destination,d2jQpcSeconds());
     if(h.haveEye[0]&&h.haveEye[1]&&h.eyePacket[0].time==h.eyePacket[1].time){auto measured=d2u::cant(h.eyePacket[0],h.eyePacket[1]);if(measured.valid)h.cant=measured;}
     if(c.eye==0&&!same)d2rec::accepted(h,c.destination,d2jQpcSeconds());
    }
    record(q,outcome);
   }
   q.complete=false;
  }
 }

 d2gpu::Observation* current=nullptr;
 for(auto& q:s.observations)if(!q.pending){current=&q;break;}
 if(!current){s.queueDrops++;fallback();return say("Queue full; Original preserved");}
 submitDecode(*current);

 auto presentationNow=preciseMilliseconds();s.observationAge=s.havePacket&&presentationNow>=s.submitted?double(presentationNow-std::max(std::min(s.submitted,s.lastFreshTick),s.stallSeenTick)):-1;
 const uint64_t ageLimit=s.carrierVersion==7?kEffStallMs:kFreshMs;
 bool gateFallback=false;
 if(!s.havePacket||s.observationAge>ageLimit){
  if(s.observationAge>ageLimit){s.havePacket=false;s.rejection="Source observation exceeded age limit; Original preserved";}
  if(selected==0||s.carrierVersion!=7||!s.color||!s.haveFallbackMap||s.fallbackGeneration!=s.generation){fallback();return say(s.rejection.empty()?"Waiting for validated D4N1 observation; Original preserved":s.rejection.c_str(),evaluated);}
  gateFallback=true;
 }

 profiler.mark(h.context.Get());current->referenceSource=s.last;current->referenceTick=s.submitted;current->referenceX=s.cropX;current->referenceY=s.cropY;current->referenceW=s.w;current->referenceH=s.h;
 uint32_t previous[88]{};previous[83]=skipAllowed;previous[84]=uint32_t(s.generation);
 previous[85]=0u;
 if(!proxyWarped&&s.warpedProxies.size()<8)s.warpedProxies.push_back(proxyResource.Get());
 const Slot& r=s;
 memcpy(previous,r.last.data(),256);previous[64]=r.fullW;previous[65]=r.fullH;previous[66]=128;previous[67]=r.h;previous[68]=d.outW;previous[69]=d.outH;previous[70]=gateFallback?0xffffffffu:uint32_t(r.observationAge);
 previous[71]=((offline()&&!GetEnvironmentVariableW(L"D2_STEREO_TEST",nullptr,0))||(presentationNow-h.eyeReady[0]<=kFreshMs+kPartnerGraceMs&&presentationNow-h.eyeReady[1]<=kFreshMs+kPartnerGraceMs))?1:0;
 previous[72]=s.eye;previous[73]=r.cropX;previous[74]=r.cropY;previous[75]=r.w;previous[76]=r.h;previous[77]=uint32_t(kFreshMs);
 previous[81]=s.carrierVersion==7?r.referenceDestinationTime:0;previous[82]=s.carrierVersion==7?uint32_t(kEffStallMs):0;
 {float guard=float(s.carrierVersion==7&&r.referenceDepth[3]?h.originGuard:.02);memcpy(&previous[80],&guard,4);}
 {auto j=d2::jitter(r.previous,r.fullW,r.fullH);float p02=float(r.previous.projection[2]+2*j[0]/std::max(r.fullW,1)),p12=float(r.previous.projection[6]-2*j[1]/std::max(r.fullH,1));memcpy(&previous[78],&p02,4);memcpy(&previous[79],&p12,4);}

 h.context->UpdateSubresource(s.previousGpu.resource.Get(),0,nullptr,previous,0,0);
 auto report=current->report.uav.Get();auto presentation=s.presentationGpu.uav.Get();auto pair=h.pairGpu.uav.Get();auto stored=s.previousGpu.srv.Get();
 h.context->CSSetUnorderedAccessViews(1,1,&report,nullptr);h.context->CSSetUnorderedAccessViews(3,1,&presentation,nullptr);h.context->CSSetUnorderedAccessViews(5,1,&pair,nullptr);
 h.context->CSSetShaderResources(2,1,&stored);h.context->CSSetShader(h.present.Get(),nullptr,0);h.context->Dispatch(1,1,1);profiler.mark(h.context.Get());
 ID3D11UnorderedAccessView* noUav[6]{};h.context->CSSetUnorderedAccessViews(0,6,noUav,nullptr);ID3D11ShaderResourceView* noView=nullptr;h.context->CSSetShaderResources(2,1,&noView);

 Cb cb{};cb.matrix[0][0]=float(td.Width);cb.matrix[0][1]=float(td.Height);cb.out[0]=d.outX;cb.out[1]=d.outY;cb.out[2]=d.outW;cb.out[3]=d.outH;cb.src[0]=d.srcX;cb.src[1]=d.srcY;cb.src[2]=d.srcW;cb.src[3]=d.srcH;cb.sizes[0]=r.w;cb.sizes[1]=r.h;cb.sizes[2]=d.srcSlice;cb.sizes[3]=d.proxySlice;cb.flags[0]=selected;cb.flags[1]=d.xform;cb.flags[2]=s.carrierVersion==7?2:0;cb.flags[3]=1;
 if(s.carrierVersion==7)for(int n=0;n<4;n++){cb.carrier[n]=s.carrierRect[n];cb.depth[n]=r.referenceDepth[n];}
 if(s.carrierVersion==7&&s.haveFallbackMap){const auto& m=s.fallbackMap;cb.matrix[0][2]=m[0];cb.matrix[0][3]=m[1];cb.matrix[1][0]=m[2];cb.matrix[1][1]=m[3];cb.matrix[1][2]=m[4];cb.matrix[1][3]=m[5];cb.matrix[2][0]=m[6];cb.matrix[2][1]=m[7];cb.matrix[2][2]=m[8];cb.matrix[2][3]=1;}
 cb.overlay[0]=0; // overlay 2: menus go through DLSS
 cb.overlay[1]=UINT(h.warpFilter>=0?h.warpFilter:r.outputFilter);
 const bool hasD4Classes=s.carrierVersionSeen>=1;
 cb.overlay[2]=(selected==2?uint32_t(h.debugOverlay)<<16:0u)|(hasD4Classes?0x80000u:0u)|(hasD4Classes&&(h.ownBodyMotion==2||(h.ownBodyMotion==1&&s.ownBodySpeed>=h.ownBodySpeed))?0x100000u:0u)|(hasD4Classes&&(h.ownBodyEye==1||h.ownBodyEye==3)?0x200000u:0u)|(hasD4Classes&&(h.ownBodyEye==2||h.ownBodyEye==3)?0x400000u:0u)|(hasD4Classes&&h.mirrorReproj?0x800000u:0u)|(selected==2&&h.uiGuard?0x1000000u:0u);
 cb.overlay[3]=0;
 if(h.debugTiming&&selected==2){static const double qpf=[]{LARGE_INTEGER f;QueryPerformanceFrequency(&f);return double(f.QuadPart);}();LARGE_INTEGER t;QueryPerformanceCounter(&t);
  const double gap=s.dbgLastQpc?double(uint64_t(t.QuadPart)-s.dbgLastQpc)*1000./qpf:0;
  const double periodMs=link.displayPeriodMs();const double lateMs=(periodMs>=5.0&&periodMs<=30.0)?periodMs*1.5:18.75;
  const uint32_t code=gap>lateMs?3u:(s.acceptedSequence!=s.dbgLastSeq?1u:2u);
  s.dbgHistory=(s.dbgHistory<<2)|code;s.dbgLastQpc=uint64_t(t.QuadPart);s.dbgLastSeq=s.acceptedSequence;cb.debug[0]=s.dbgHistory;cb.debug[1]=1;}

 d2rec::tick(h,s,selected);
 ID3D11ShaderResourceView* extra[]={s.presentationGpu.srv.Get(),d.source,r.depthCopyView.Get(),((h.debugOverlay==5||h.uiGuard)&&selected==2)?current->overlayView.Get():nullptr};
 h.context->CSSetShaderResources(1,4,extra);
 ID3D11ShaderResourceView* refEyeView=((hasD4Classes&&(h.mirrorReproj||h.ownBodyEye==3))||h.uiGuard)&&selected==2?s.colorView.Get():nullptr;
 h.context->CSSetShaderResources(7,1,&refEyeView);
 ID3D11ShaderResourceView* refOverlayView=(h.uiGuard&&selected==2&&r.overlayCopyView)?r.overlayCopyView.Get():nullptr;
 h.context->CSSetShaderResources(10,1,&refOverlayView);
 auto* filteredInput=selected==2?r.resultView.Get():s.colorView.Get();
 ID3D11ShaderResourceView* currDepthView=((hasD4Classes&&(h.ownBodyEye||h.mirrorReproj))||h.debugOverlay)&&selected==2?current->depthView.Get():nullptr;
 h.context->CSSetShaderResources(12,1,&currDepthView);
 dispatch(h,filteredInput,d.proxy,cb,nullptr);
 if(selected==2)d2rec::warp(h,s,d,filteredInput,cb,nullptr);
 {ID3D11ShaderResourceView* none4[4]{};h.context->CSSetShaderResources(1,4,none4);ID3D11ShaderResourceView* none1=nullptr;h.context->CSSetShaderResources(7,1,&none1);h.context->CSSetShaderResources(10,1,&none1);h.context->CSSetShaderResources(12,1,&none1);}
 h.context->CopyResource(current->staging.Get(),current->report.resource.Get());h.context->End(current->ready.Get());
 if(gateFallback)return say(s.rejection.empty()?"Waiting for validated D4N1 observation; GPU fallback at this frame's own pose":s.rejection.c_str(),evaluated);
 return say(evaluated?"NGX evaluated; D4N1 stereo presentation":"Validated D4N1 observation; GPU-gated presentation",evaluated);
}
