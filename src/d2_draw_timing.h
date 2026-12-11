// Step 12 (updates/plan-image-quality/PLAN.md): every bridge draw timed over a window, to find out why the sampled
// per-draw figure (Slot::tickTimer, one draw per stream every 250 ms, status.json tickGpuAvgMs) overstates the
// bridge's GPU time. The headset benchmark of dlssflow3-7 with preset M added it up to 1005 ms of GPU per second.
//  - control.ini drawTiming is a counter: each new value starts a window of drawTimingSeconds (default 10, 1 to 60).
//    Offline (dlssflow3_replay.exe) D2_DRAW_TIMING=<seconds> starts one at the first draw.
//  - Each draw gets its own disjoint query and timestamp pair around the whole call (d2_gpu_entry.h gpuEvaluate),
//    read a few draws later without flushing, plus the CPU time at entry and exit.
//  - When the window ends, the rows go to draw-timing-<window>.csv beside status.json and a summary to status.json
//    "drawTiming".
// One immediate context cannot run two draws at once, so the spans never overlap each other. What the log can show
// is a span much longer than the call's GPU work: the GPU ran other processes' work inside it, or sat idle while the
// CPU was still recording the call (flags: the status write and the control.ini read), and which draws the 250 ms
// sampler picks (flag Sampled).
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
namespace d2draw {
using Microsoft::WRL::ComPtr;
enum Flag:uint32_t{Ngx=1,Accepted=2,StatusWritten=4,SettingsRead=8,SkipAllowed=16,Submitted=32,Sampled=64};
inline double qpcMs(){static const double f=[]{LARGE_INTEGER v;QueryPerformanceFrequency(&v);return double(v.QuadPart);}();LARGE_INTEGER c;QueryPerformanceCounter(&c);return double(c.QuadPart)*1000./f;}
struct Row{uint64_t key=0;int eye=-1;uint32_t flags=0;double enterMs=0,exitMs=0;uint64_t ticksBegin=0,ticksEnd=0;double frequency=0;bool disjoint=false;};
struct Entry{ComPtr<ID3D11Query> disjoint,begin,end;bool pending=false;Row row;};
struct Log{
 int command=0,seconds=10,window=0;bool active=false,draining=false;double startMs=0,untilMs=0,drainUntil=0;
 std::vector<Entry> ring;std::vector<Row> rows;uint64_t lost=0;std::wstring folder;
 std::string summary="null";   // the last finished window, as JSON
 // control.ini drawTiming / drawTimingSeconds, read with the other settings (every 500 ms). The value found at the
 // first read is only remembered: control.ini keeps the counter across sessions.
 bool seen=false,offlineTried=false;
 void setting(int value,int length){seconds=std::clamp(length,1,60);if(!seen){seen=true;command=value;return;}if(value!=command){command=value;start();}}
 void start(){if(active||draining)return;active=true;window++;startMs=qpcMs();untilMs=startMs+seconds*1000.;rows.clear();lost=0;}
 // Reads every finished entry; ends the window and writes it out once its time is up and the last entries are read.
 void poll(ID3D11DeviceContext* c){
  for(auto& e:ring){if(!e.pending)continue;D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};UINT64 a=0,b=0;
   if(c->GetData(e.disjoint.Get(),&dj,sizeof(dj),D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK||c->GetData(e.begin.Get(),&a,8,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK||c->GetData(e.end.Get(),&b,8,D3D11_ASYNC_GETDATA_DONOTFLUSH)!=S_OK)continue;
   e.pending=false;e.row.ticksBegin=a;e.row.ticksEnd=b;e.row.frequency=double(dj.Frequency);e.row.disjoint=dj.Disjoint||!dj.Frequency;rows.push_back(e.row);}
  const double now=qpcMs();
  if(active&&now>=untilMs){active=false;draining=true;drainUntil=now+1000;}
  if(draining){bool left=false;for(auto& e:ring)left|=e.pending;if(!left||now>=drainUntil){for(auto& e:ring)if(e.pending){e.pending=false;lost++;}draining=false;write();}}
 }
 // One draw: returns the entry the call fills (nullptr outside a window).
 Entry* begin(ID3D11Device* dev,ID3D11DeviceContext* c,const std::wstring& out,uint64_t key,int eye){
  poll(c);folder=out;if(!active)return nullptr;
  Entry* e=nullptr;for(auto& x:ring)if(!x.pending){e=&x;break;}
  if(!e){if(ring.size()>=256){lost++;return nullptr;}
   Entry created{};D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
   if(FAILED(dev->CreateQuery(&q,&created.disjoint)))return nullptr;
   q.Query=D3D11_QUERY_TIMESTAMP;
   if(FAILED(dev->CreateQuery(&q,&created.begin))||FAILED(dev->CreateQuery(&q,&created.end)))return nullptr;
   ring.push_back(std::move(created));e=&ring.back();}
  e->row=Row{};e->row.key=key;e->row.eye=eye;e->row.enterMs=qpcMs()-startMs;c->Begin(e->disjoint.Get());c->End(e->begin.Get());return e;
 }
 void finish(ID3D11DeviceContext* c,Entry& e,uint32_t flags){c->End(e.end.Get());c->End(e.disjoint.Get());e.row.flags=flags;e.row.exitMs=qpcMs()-startMs;e.pending=true;}
 static double span(const Row& r){return r.disjoint||r.ticksEnd<r.ticksBegin?-1:double(r.ticksEnd-r.ticksBegin)*1000./r.frequency;}
 void write(){
  std::sort(rows.begin(),rows.end(),[](const Row& a,const Row& b){return a.enterMs<b.enterMs;});
  uint64_t first=0;double frequency=0;for(auto& r:rows)if(!r.disjoint&&(!first||r.ticksBegin<first)){first=r.ticksBegin;frequency=r.frequency;}
  auto path=folder+L"\\draw-timing-"+std::to_wstring(window)+L".csv";FILE* f=_wfopen(path.c_str(),L"wb");
  if(f)fprintf(f,"key,eye,flags,ngx,accepted,statusWritten,settingsRead,skipAllowed,submitted,sampled,enterMs,exitMs,cpuMs,gpuBeginMs,gpuEndMs,spanMs\n");
  // Summary: all draws, the draws the 250 ms sampler picks, NGX draws, and the draws that wrote status.json or read control.ini.
  struct Sum{double ms=0;size_t n=0;void add(double v){if(v>=0){ms+=v;n++;}}double mean()const{return n?ms/n:0;}};
  Sum all,sampled,ngx,plain,status,settings,cpu,cpuSampled;double gpuFirst=1e300,gpuLast=-1e300;
  for(auto& r:rows){const double s=span(r);const double gb=r.disjoint||!frequency?-1:double(int64_t(r.ticksBegin-first))*1000./frequency,ge=gb<0||s<0?-1:gb+s;
   all.add(s);cpu.add(r.exitMs-r.enterMs);if(r.flags&Sampled){sampled.add(s);cpuSampled.add(r.exitMs-r.enterMs);}if(r.flags&Ngx)ngx.add(s);else if(!(r.flags&(StatusWritten|SettingsRead)))plain.add(s);if(r.flags&StatusWritten)status.add(s);if(r.flags&SettingsRead)settings.add(s);
   if(gb>=0){gpuFirst=std::min(gpuFirst,gb);gpuLast=std::max(gpuLast,ge);}
   if(f)fprintf(f,"%llu,%d,%u,%d,%d,%d,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n",(unsigned long long)r.key,r.eye,r.flags,(r.flags&Ngx)?1:0,(r.flags&Accepted)?1:0,(r.flags&StatusWritten)?1:0,(r.flags&SettingsRead)?1:0,(r.flags&SkipAllowed)?1:0,(r.flags&Submitted)?1:0,(r.flags&Sampled)?1:0,r.enterMs,r.exitMs,r.exitMs-r.enterMs,gb,ge,s);}
  if(f)fclose(f);
  const double wall=rows.empty()?0:(rows.back().exitMs-rows.front().enterMs)/1000.;
  char text[1024];snprintf(text,sizeof text,"{\"window\":%d,\"seconds\":%.3f,\"draws\":%zu,\"lost\":%llu,\"meanSpanMs\":%.4f,\"spanMsPerSecond\":%.2f,\"sampledDraws\":%zu,\"sampledMeanSpanMs\":%.4f,\"ngxDraws\":%zu,\"ngxMeanSpanMs\":%.4f,\"plainMeanSpanMs\":%.4f,\"statusDraws\":%zu,\"statusMeanSpanMs\":%.4f,\"settingsDraws\":%zu,\"settingsMeanSpanMs\":%.4f,\"meanCpuMs\":%.4f,\"sampledMeanCpuMs\":%.4f,\"gpuExtentSeconds\":%.3f}",
   window,wall,all.n,(unsigned long long)lost,all.mean(),wall>0?all.ms/wall:0.,sampled.n,sampled.mean(),ngx.n,ngx.mean(),plain.mean(),status.n,status.mean(),settings.n,settings.mean(),cpu.mean(),cpuSampled.mean(),gpuLast>gpuFirst?(gpuLast-gpuFirst)/1000.:0.);
  summary=text;rows.clear();
 }
};
}
