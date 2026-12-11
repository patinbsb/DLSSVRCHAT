// Step 12 (updates/plan-image-quality/PLAN.md): GPU time per process from Windows, the counter Task Manager shows
// (PDH "\GPU Engine(*)\Running Time": cumulative engine running time per process, adapter and engine, in 100 ns).
// Unlike timestamps around the bridge's own work, it counts only the time the process's own work ran on an engine,
// so it cannot include other processes' work or idle gaps, and it does not depend on which draws are sampled.
// The bridge runs inside vrcompositor.exe, so its cost on the headset is the compositor's time with DLSS on minus
// with DLSS off (src/launcher_fps.h Benchmark). The replay (tests/native_eye_test.cpp, D2_PROCESS_GPU) reads its own.
// Instance names: pid_<pid>_luid_<high>_<low>_phys_<n>_eng_<n>_engtype_<type>. Engines of one process can run at the
// same time (3D and copy), so the times of different engine types are reported apart and not added.
#pragma once
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <map>
#include <string>
#include <vector>
#pragma comment(lib,"pdh.lib")
namespace gputime {
struct Engine{uint32_t pid=0;std::wstring adapter;int engine=0;std::wstring type;uint64_t time=0;}; // time: 100 ns units
struct Snapshot{bool valid=false;double atMs=0;std::vector<Engine> engines;};
inline double nowMs(){static const double f=[]{LARGE_INTEGER v;QueryPerformanceFrequency(&v);return double(v.QuadPart);}();LARGE_INTEGER c;QueryPerformanceCounter(&c);return double(c.QuadPart)*1000./f;}
inline bool parse(const wchar_t* name,Engine& e){
 // pid_1364_luid_0x00000000_0x00013894_phys_0_eng_0_engtype_3d
 unsigned pid=0;wchar_t hi[24]{},lo[24]{};int phys=0,eng=0;const wchar_t* t=wcsstr(name,L"_engtype_");if(!t)return false;
 if(swscanf_s(name,L"pid_%u_luid_%23[^_]_%23[^_]_phys_%d_eng_%d",&pid,hi,24,lo,24,&phys,&eng)!=5)return false;
 e.pid=pid;e.adapter=std::wstring(hi)+L"_"+lo+L"_"+std::to_wstring(phys);e.engine=eng;e.type=t+9;for(auto& ch:e.type)ch=towlower(ch);return true;
}
class Reader{
 PDH_HQUERY query=nullptr;PDH_HCOUNTER counter=nullptr;bool failed=false;
public:
 Reader()=default;Reader(const Reader&)=delete;Reader& operator=(const Reader&)=delete;
 ~Reader(){if(query)PdhCloseQuery(query);}
 bool open(){
  if(query)return true;if(failed)return false;
  if(PdhOpenQueryW(nullptr,0,&query)!=ERROR_SUCCESS){query=nullptr;failed=true;return false;}
  if(PdhAddEnglishCounterW(query,L"\\GPU Engine(*)\\Running Time",0,&counter)!=ERROR_SUCCESS){PdhCloseQuery(query);query=nullptr;failed=true;return false;}
  return true;
 }
 // One reading of every process's engines. The wildcard is expanded again at each collection, so processes that
 // started after open() are included.
 Snapshot take(){
  Snapshot s;if(!open())return s;if(PdhCollectQueryData(query)!=ERROR_SUCCESS)return s;s.atMs=nowMs();
  DWORD bytes=0,count=0;PDH_STATUS st=PdhGetRawCounterArrayW(counter,&bytes,&count,nullptr);if(st!=PDH_MORE_DATA)return s;
  std::vector<unsigned char> buffer(bytes);auto* items=reinterpret_cast<PDH_RAW_COUNTER_ITEM_W*>(buffer.data());
  if(PdhGetRawCounterArrayW(counter,&bytes,&count,items)!=ERROR_SUCCESS)return s;
  for(DWORD k=0;k<count;k++){Engine e;if(!parse(items[k].szName,e))continue;e.time=uint64_t(items[k].RawValue.FirstValue);s.engines.push_back(e);}
  s.valid=true;return s;
 }
};
// The process ids of the processes whose executable has this name (for example L"vrcompositor.exe").
inline std::vector<uint32_t> processIds(const wchar_t* exe);
// What a set of processes used between two snapshots, per engine type, in ms of engine time per second of wall time.
// An engine instance that is missing at the end or whose time went down makes the result invalid.
struct Use{bool valid=false;double seconds=0;std::map<std::wstring,double> msPerSecond;double main=0;};
// The engine types whose work runs on the GPU's shader engines: the main measure. Copy, video and the others are
// reported beside it.
inline bool shaderEngine(const std::wstring& type){return type==L"3d"||type==L"vr"||type.rfind(L"compute",0)==0||type==L"graphics_1";}
inline Use use(const Snapshot& a,const Snapshot& b,const std::vector<uint32_t>& pids){
 Use u;if(!a.valid||!b.valid||b.atMs<=a.atMs)return u;u.seconds=(b.atMs-a.atMs)/1000.;u.valid=true;
 auto wanted=[&](uint32_t pid){return std::find(pids.begin(),pids.end(),pid)!=pids.end();};
 for(auto& x:a.engines){if(!wanted(x.pid))continue;const Engine* y=nullptr;for(auto& z:b.engines)if(z.pid==x.pid&&z.adapter==x.adapter&&z.engine==x.engine&&z.type==x.type){y=&z;break;}
  if(!y||y->time<x.time){u.valid=false;continue;}
  const double ms=double(y->time-x.time)/1e4/u.seconds;u.msPerSecond[x.type]+=ms;}
 for(auto& [type,ms]:u.msPerSecond)if(shaderEngine(type))u.main+=ms;return u;
}
// The busiest engine instance over all processes (3D engines only): the fraction of the time it ran anything.
inline double busiest(const Snapshot& a,const Snapshot& b){
 if(!a.valid||!b.valid||b.atMs<=a.atMs)return -1;std::map<std::wstring,double> engines;const double seconds=(b.atMs-a.atMs)/1000.;
 for(auto& x:a.engines){if(!shaderEngine(x.type))continue;for(auto& y:b.engines)if(y.pid==x.pid&&y.adapter==x.adapter&&y.engine==x.engine&&y.type==x.type){if(y.time>=x.time)engines[x.adapter+L"/"+std::to_wstring(x.engine)]+=double(y.time-x.time)/1e7/seconds;break;}}
 double best=0;for(auto& [k,v]:engines)best=std::max(best,v);return best;
}
}
#include <tlhelp32.h>
inline std::vector<uint32_t> gputime::processIds(const wchar_t* exe){
 std::vector<uint32_t> out;HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);if(snap==INVALID_HANDLE_VALUE)return out;
 PROCESSENTRY32W e{};e.dwSize=sizeof(e);if(Process32FirstW(snap,&e))do{if(_wcsicmp(e.szExeFile,exe)==0)out.push_back(e.th32ProcessID);}while(Process32NextW(snap,&e));
 CloseHandle(snap);return out;
}
