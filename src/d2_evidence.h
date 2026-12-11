#pragma once
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <map>
#include <string>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include "d2_alphaStats.h"
namespace d2evidence {
// native-eye-3: Item.appendPath set = append json to that file (header first when the file is new or was rotated).
// Motion clip (d2_clip_ops.h): bgra set = swap red and blue on this thread before writing (the compositor thread only copies rows).
struct Item {std::wstring prefix,alias;std::string json;std::vector<uint8_t> rgba;std::wstring appendPath;std::string header;bool bgra=false;};
class Writer {
 std::mutex mutex;std::condition_variable wake;std::deque<Item> queue;bool stop=false;std::thread worker;
 static void append(const Item& item){
  std::filesystem::path path(item.appendPath);std::error_code ec;std::filesystem::create_directories(path.parent_path(),ec);
  auto size=std::filesystem::exists(path,ec)?std::filesystem::file_size(path,ec):0;if(ec)size=0;
  if(size>20ull*1024*1024){auto previous=path;previous.replace_filename(path.stem().wstring()+L".prev"+path.extension().wstring());std::filesystem::remove(previous,ec);std::filesystem::rename(path,previous,ec);size=0;}
  std::ofstream out(path,std::ios::binary|std::ios::app);if(size==0)out<<item.header;out<<item.json;
 }
 void run(){for(;;){Item item;{std::unique_lock<std::mutex> lock(mutex);wake.wait(lock,[&]{return stop||!queue.empty();});if(stop&&queue.empty())return;item=std::move(queue.front());queue.pop_front();}try{if(!item.appendPath.empty()){append(item);continue;}std::filesystem::create_directories(std::filesystem::path(item.prefix).parent_path());if(item.bgra)for(size_t pixel=0;pixel+3<item.rgba.size();pixel+=4)std::swap(item.rgba[pixel],item.rgba[pixel+2]);if(!item.rgba.empty()){std::ofstream raw(std::filesystem::path(item.prefix+L".rgba"),std::ios::binary);raw.write((char*)item.rgba.data(),item.rgba.size());}auto temporary=item.prefix+L".json.tmp",target=item.prefix+L".json";std::ofstream metadata{std::filesystem::path(temporary)};metadata<<item.json;metadata.close();MoveFileExW(temporary.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING);if(!item.alias.empty()){std::filesystem::copy_file(item.prefix+L".rgba",item.alias+L".rgba",std::filesystem::copy_options::overwrite_existing);std::filesystem::copy_file(item.prefix+L".json",item.alias+L".json",std::filesystem::copy_options::overwrite_existing);}}catch(...){}}}
 public:
 Writer():worker([this]{run();}){}
 size_t queued(){std::lock_guard<std::mutex> lock(mutex);return queue.size();}
 ~Writer(){{std::lock_guard<std::mutex> lock(mutex);stop=true;}wake.notify_one();worker.join();}
 // (native-eye-3: room for 10 image captures + extra headroom for metadata/log items; only stale status.json overwrites may be replaced, never clip.json / report.json / diag-log-2.csv.)
 bool push(Item item){
  std::lock_guard<std::mutex> lock(mutex);
  const auto isStatus=[](const Item& x){return x.rgba.empty()&&x.appendPath.empty()&&x.prefix.size()>=7&&x.prefix.compare(x.prefix.size()-7,7,L"\\status")==0;};
  if(isStatus(item)){for(auto it=queue.begin();it!=queue.end();++it)if(isStatus(*it)){*it=std::move(item);wake.notify_one();return true;}}
  if(!item.rgba.empty()){
   size_t images=0;for(const auto& x:queue)if(!x.rgba.empty())images++;
   if(images>=10)return false;
  }else if(queue.size()>=64){return false;}
  queue.push_back(std::move(item));wake.notify_one();return true;
 }
};
struct Pending {Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;Microsoft::WRL::ComPtr<ID3D11Query> ready;UINT width=0,height=0,format=28,slice=0;uint64_t tick=0,key=0;int eye=-1;std::string reason;std::wstring directory,alias;uint64_t session=0,referenceTick=0,bytes=0;std::array<uint32_t,256> validation{};std::array<uint32_t,64> reference{};bool hasValidation=false,hasReference=false;int roi[4]{};};
// native-eye-3: alpha statistics of one region of the eye texture (strided grid; d2_stats.hlsl).
struct AlphaRegion {uint32_t samples=0,carrier=0,opaque=0,zero=0,levels=0;};
// Per stream (Slot) diagnostics: alpha statistics with their asynchronous read, transport code counts, the
// diag-log.csv state and the lever-event capture schedule.
struct StreamDiag {
 Microsoft::WRL::ComPtr<ID3D11Buffer> out,staging;Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;Microsoft::WRL::ComPtr<ID3D11Query> ready;
 bool pending=false,haveStats=false;uint64_t runAt=0,statsAt=0;AlphaRegion region[2]; // [0] picture rectangle, [1] whole texture
 uint64_t codes[8]{};                                   // q.result[192] of every completed read (0 = clean)
 // Block 3 (2026-11-21, the 3x headset session: code 4 at every candidate): of the reads with code 3 or 4, how many carried
 // each damage flag (Report 196 failed codewords, 197 nonzero padding, 198 header disagreement, 203 failed metadata
 // codewords), the corrected bytes, and the last such read's candidate size and the eye size its bootstrap header gave.
 uint64_t damage[4]{},prevDamage[4]{},corrected=0,prevCorrected=0;uint32_t failCode=0,failW=0,failH=0,headerW=0,headerH=0;
 uint64_t lineAt=0,prevOutcomes[12]{},prevCodes[8]{};bool haveStamped=false;float stamped=0;
 uint64_t leverSeen=0;uint32_t leverDone=0;
};
class Session {
 Writer writer;std::vector<Pending> pending;std::map<std::string,int> counts;uint64_t reserved=0,diskBytes=0;std::wstring directory,rootDirectory;
 std::map<const void*,StreamDiag> streams;
 Microsoft::WRL::ComPtr<ID3D11ComputeShader> statsShader;Microsoft::WRL::ComPtr<ID3D11Buffer> statsConstants;bool statsFailed=false;
 std::string diagBacklog;
 public:
 uint64_t id=0;bool enabled=false;
 // Evidence window: at most windowCap captures per (stream key, reason); a new window starts with the session,
 // on every lever event (setSuite) and on testSession (start). Disk budget: written rgba per session.
 int windowCap=4;uint64_t diskBudget=12ull*1024*1024*1024; // native-eye-3: a full headset suite takes about 25 lever windows x 8 whole-texture captures (~3.6 GB); captures also stop while the disk has under 20 GB free
 // The launcher's suite (control.ini leverEvent / suitePhase). leverCounter changes open a window and a capture schedule.
 uint64_t leverCounter=0,leverAt=0;bool leverBaseline=false;std::string suitePhase;
 // Motion clip (d2_clip_ops.h): a whole item for the writer thread; false when its queue is full (retry later).
 bool item(Item one){return writer.push(std::move(one));}
 bool room(){return writer.queued()<8;} // (push takes the item even when it refuses it: ask first)
 bool text(const std::wstring& path,const std::string& json){Item item;item.prefix=path;item.json=json;return writer.push(std::move(item));}
 void start(const std::wstring& root,uint64_t tick){id=tick;enabled=true;reserved=0;diskBytes=0;counts.clear();rootDirectory=root;directory=root+L"\\sessions\\"+std::to_wstring(tick);}
 void newWindow(){counts.clear();}
 // Called at the 500 ms control poll. The first reading is the baseline (a stale control.ini must not start a window);
 // a later change to a non-zero counter is a lever event at `now`.
 void setSuite(int counter,const std::string& phase,uint64_t now){
  suitePhase.clear();for(char c:phase)suitePhase+=(c>=33&&c<127&&c!=','&&c!='"'&&c!='\\')?c:'_';
  if(!leverBaseline){leverBaseline=true;leverCounter=uint64_t(counter);return;}
  if(uint64_t(counter)!=leverCounter){leverCounter=uint64_t(counter);if(counter!=0){leverAt=now;newWindow();}}
 }
 bool request(ID3D11Device* device,ID3D11DeviceContext* context,ID3D11Texture2D* snapshot,uint64_t key,int eye,uint64_t tick,const std::string& reason,UINT slice=0,const uint32_t* validation=nullptr,const uint32_t* reference=nullptr,uint64_t referenceTick=0,int roiX=0,int roiY=0,int roiW=0,int roiH=0){
  const bool manual=reason=="manual";const std::string countKey=std::to_string(key)+"|"+reason;
  if(!enabled||pending.size()>=8||(!manual&&counts[countKey]>=windowCap))return false;D3D11_TEXTURE2D_DESC d{};snapshot->GetDesc(&d);uint64_t bytes=uint64_t(d.Width)*d.Height*4;if(reserved+bytes>256ull*1024*1024||diskBytes+reserved+bytes>diskBudget)return false;{ULARGE_INTEGER freeBytes{};if(GetDiskFreeSpaceExW(rootDirectory.c_str(),&freeBytes,nullptr,nullptr)&&freeBytes.QuadPart<20ull*1024*1024*1024+bytes)return false;}
  Pending p;p.width=d.Width;p.height=d.Height;p.format=d.Format;p.tick=tick;p.key=key;p.eye=eye;p.reason=reason;p.slice=slice;p.bytes=bytes;if(validation){memcpy(p.validation.data(),validation,1024);p.hasValidation=true;}if(reference){memcpy(p.reference.data(),reference,256);p.hasReference=true;p.referenceTick=referenceTick;p.roi[0]=roiX;p.roi[1]=roiY;p.roi[2]=roiW;p.roi[3]=roiH;}p.directory=directory;p.session=id;if(manual)p.alias=rootDirectory+L"\\eye-capture";d.Usage=D3D11_USAGE_STAGING;d.BindFlags=d.MiscFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
  if(FAILED(device->CreateTexture2D(&d,nullptr,&p.staging)))return false;D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};if(FAILED(device->CreateQuery(&q,&p.ready)))return false;context->CopyResource(p.staging.Get(),snapshot);context->End(p.ready.Get());reserved+=bytes;if(!manual)counts[countKey]++;pending.push_back(std::move(p));return true;
 }
 void poll(ID3D11DeviceContext* context){for(auto it=pending.begin();it!=pending.end();){if(context->GetData(it->ready.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK){++it;continue;}D3D11_MAPPED_SUBRESOURCE m{};if(context->Map(it->staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m)!=S_OK){++it;continue;}Item item;item.alias=it->alias;item.prefix=it->directory+L"\\"+std::to_wstring(it->key)+L"-"+std::to_wstring(it->tick)+L"-"+std::wstring(it->reason.begin(),it->reason.end());item.rgba.resize(size_t(it->width)*it->height*4);for(UINT y=0;y<it->height;y++)memcpy(item.rgba.data()+size_t(y)*it->width*4,(char*)m.pData+size_t(y)*m.RowPitch,it->width*4);context->Unmap(it->staging.Get(),0);if(it->format==DXGI_FORMAT_B8G8R8A8_UNORM||it->format==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB||it->format==DXGI_FORMAT_B8G8R8A8_TYPELESS)for(size_t pixel=0;pixel<item.rgba.size();pixel+=4)std::swap(item.rgba[pixel],item.rgba[pixel+2]);item.json="{\"width\":"+std::to_string(it->width)+",\"height\":"+std::to_string(it->height)+",\"tick\":"+std::to_string(it->tick)+",\"key\":"+std::to_string(it->key)+",\"eye\":"+std::to_string(it->eye)+",\"slice\":"+std::to_string(it->slice)+",\"reason\":\""+it->reason+"\",\"session\":"+std::to_string(it->session)+",\"source\":\"owned compositor snapshot\"}";if(it->hasValidation||it->hasReference){item.json.pop_back();if(it->hasValidation){item.json+=",\"validationWords\":[";for(int n=0;n<256;n++){if(n)item.json+=",";item.json+=std::to_string(it->validation[n]);}item.json+="]";}if(it->hasReference){item.json+=",\"presentationSourceTick\":"+std::to_string(it->referenceTick)+",\"presentationSourceWords\":[";for(int n=0;n<64;n++){if(n)item.json+=",";item.json+=std::to_string(it->reference[n]);}item.json+="],\"sourceCrop\":["+std::to_string(it->roi[0])+","+std::to_string(it->roi[1])+","+std::to_string(it->roi[2])+","+std::to_string(it->roi[3])+"]";}item.json+="}";}if(it->reason=="manual"){uint64_t histogram[256]{};for(size_t n=3;n<item.rgba.size();n+=4)histogram[item.rgba[n]]++;item.json.pop_back();item.json+=",\"format\":"+std::to_string(it->format)+",\"alphaHistogram\":[";for(int n=0;n<256;n++){if(n)item.json+=",";item.json+=std::to_string(histogram[n]);}item.json+="]}";}
   // (native-eye-3: the staging copy is no longer in flight; its reservation ends, and written bytes count against the disk budget.)
   if(it->session==id)reserved=reserved>=it->bytes?reserved-it->bytes:0;const uint64_t written=item.rgba.size();if(writer.push(std::move(item))&&it->session==id)diskBytes+=written;it=pending.erase(it);}}

 // ---- native-eye-3 per-stream diagnostics ----
 StreamDiag& stream(const void* slot){return streams[slot];}
 void eraseStream(const void* slot){streams.erase(slot);}
 const StreamDiag* find(const void* slot)const{auto it=streams.find(slot);return it==streams.end()?nullptr:&it->second;}
 // Reads a finished statistics dispatch without waiting.
 void statsPoll(StreamDiag& sd,ID3D11DeviceContext* context){
  if(!sd.pending||!sd.ready)return;
  if(context->GetData(sd.ready.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)return;
  D3D11_MAPPED_SUBRESOURCE m{};if(context->Map(sd.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m)!=S_OK)return;
  const uint32_t* w=static_cast<const uint32_t*>(m.pData);
  for(int r=0;r<2;r++){const uint32_t* v=w+r*12;AlphaRegion& a=sd.region[r];a.samples=v[0];a.carrier=v[1];a.opaque=v[2];a.zero=v[3];uint32_t levels=0;for(int k=4;k<12;k++){uint32_t bits=v[k];while(bits){levels++;bits&=bits-1;}}a.levels=levels;}
  context->Unmap(sd.staging.Get(),0);sd.pending=false;sd.haveStats=true;sd.statsAt=sd.runAt;
 }
 // Every ~500 ms: counts alpha classes and distinct levels over a strided grid of the picture rectangle and of the
 // whole texture (rect = x, y, w, h). The result is read by statsPoll a tick or more later.
 void statsRun(StreamDiag& sd,ID3D11Device* device,ID3D11DeviceContext* context,ID3D11ShaderResourceView* source,UINT slice,const UINT* picture,const UINT* whole,uint64_t now){
  if(statsFailed||sd.pending||(sd.runAt&&now-sd.runAt<500)||!picture[2]||!picture[3]||!whole[2]||!whole[3])return;
  if(!statsShader){if(FAILED(device->CreateComputeShader(g_d2_alphaStats,sizeof(g_d2_alphaStats),nullptr,&statsShader))){statsFailed=true;return;}D3D11_BUFFER_DESC cb{};cb.ByteWidth=48;cb.Usage=D3D11_USAGE_DEFAULT;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(device->CreateBuffer(&cb,nullptr,&statsConstants))){statsFailed=true;return;}}
  if(!sd.out){
   D3D11_BUFFER_DESC b{};b.ByteWidth=96;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_UNORDERED_ACCESS;b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
   D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=DXGI_FORMAT_R32_TYPELESS;u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;u.Buffer.NumElements=24;u.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;
   D3D11_BUFFER_DESC s{};s.ByteWidth=96;s.Usage=D3D11_USAGE_STAGING;s.CPUAccessFlags=D3D11_CPU_ACCESS_READ;D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
   if(FAILED(device->CreateBuffer(&b,nullptr,&sd.out))||FAILED(device->CreateUnorderedAccessView(sd.out.Get(),&u,&sd.uav))||FAILED(device->CreateBuffer(&s,nullptr,&sd.staging))||FAILED(device->CreateQuery(&q,&sd.ready))){sd.out.Reset();return;}
  }
  uint64_t area=std::max<uint64_t>(uint64_t(picture[2])*picture[3],uint64_t(whole[2])*whole[3]);UINT step=area/16>2000000?8:4;
  UINT widest=std::max(picture[2],whole[2]),tallest=std::max(picture[3],whole[3]);
  UINT cb[12]={picture[0],picture[1],picture[2],picture[3],whole[0],whole[1],whole[2],whole[3],slice,step,0,0};
  context->UpdateSubresource(statsConstants.Get(),0,nullptr,cb,0,0);const UINT zero[4]{};context->ClearUnorderedAccessViewUint(sd.uav.Get(),zero);
  auto constants=statsConstants.Get();auto uav=sd.uav.Get();
  context->CSSetShader(statsShader.Get(),nullptr,0);context->CSSetConstantBuffers(0,1,&constants);context->CSSetShaderResources(0,1,&source);context->CSSetUnorderedAccessViews(0,1,&uav,nullptr);
  context->Dispatch(((widest+step-1)/step+7)/8,((tallest+step-1)/step+7)/8,2);
  ID3D11UnorderedAccessView* noUav=nullptr;ID3D11ShaderResourceView* noView=nullptr;ID3D11Buffer* noBuffer=nullptr;context->CSSetUnorderedAccessViews(0,1,&noUav,nullptr);context->CSSetShaderResources(0,1,&noView);context->CSSetConstantBuffers(0,1,&noBuffer);
  context->CopyResource(sd.staging.Get(),sd.out.Get());context->End(sd.ready.Get());sd.pending=true;sd.runAt=now;
 }
 // status.json fragment: "alphaPicture":{...},"alphaWhole":{...},"transportCodes":[c0..c7] (no leading comma).
 std::string streamJson(const void* slot,uint64_t now)const{
  auto sd=find(slot);char buffer[640];std::string out;
  for(int r=0;r<2;r++){AlphaRegion a;long long age=-1;if(sd&&sd->haveStats){a=sd->region[r];age=now>=sd->statsAt?(long long)(now-sd->statsAt):0;}
   double n=std::max<uint32_t>(a.samples,1);snprintf(buffer,sizeof buffer,"%s\"%s\":{\"samples\":%u,\"carrierFrac\":%.4f,\"opaqueFrac\":%.4f,\"zeroFrac\":%.4f,\"levels\":%u,\"ageMs\":%lld}",r?",":"",r?"alphaWhole":"alphaPicture",a.samples,a.carrier/n,a.opaque/n,a.zero/n,a.levels,age);out+=buffer;}
  out+=",\"transportCodes\":[";for(int k=0;k<8;k++){out+=(k?",":"")+std::to_string(sd?sd->codes[k]:0);}out+="]";return out;
 }
 // diag-log.csv: lines are appended by the writer thread; a line the full queue refused is kept for the next call.
 void diagClear(){diagBacklog.clear();}
 void diagAppend(const std::string& line){
  static const char header[]="wall,tick,key,eye,mode,suitePhase,leverEvent,texW,texH,candW,candH,goodW,goodH,hintW,hintH,searching,failedCycles,pictureVerified,stampedTime,"
   "dFresh,dRepeat,dTransport,dOrigin,dCoverage,dExpired,dGeneration,dJitter,dSuperseded,dStale,dHeld,dOlder,dCode0,dCode1,dCode2,dCode3,dCode4,dCode5,dCode6,dCode7,"
   "picCarrierFrac,picOpaqueFrac,picZeroFrac,picLevels,wholeCarrierFrac,wholeLevels,statsAgeMs,ngxEvaluations,tickGpuMs,dlssW,dlssH,"
   "dFailedCodewords,dPadding,dHeaderDisagree,dFailedMetadata,dCorrectedBytes,failCode,failW,failH,headerW,headerH\n";
  if(!enabled)return;if(diagBacklog.size()<(1u<<20))diagBacklog+=line;
  Item item;item.appendPath=rootDirectory+L"\\diag-log-2.csv"; /* (Block 3: ten columns more than diag-log.csv, whose header stays as it was) */item.header=header;item.json=diagBacklog;if(writer.push(std::move(item)))diagBacklog.clear();
 }
};
}
