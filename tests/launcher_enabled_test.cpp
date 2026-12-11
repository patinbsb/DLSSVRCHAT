// The launcher's DLSSFLOW3Enabled rule (src/launcher_enabled.h): no sends while the carrier is present, "on" every 2 s while
// it is missing in DLSS mode, none in Original, a benchmark native phase or a suite silence, the mode once when VRChat starts.
#include "launcher_enabled.h"
#include <cstdio>
#include <string>
#include <vector>
using namespace d3enabled;
static int g_fail=0;
static void expect(bool ok,const std::string& what){printf("  %s %s\n",ok?"ok  ":"FAIL",what.c_str());if(!ok)g_fail++;}
struct Run {Rule rule;uint64_t now=1000000;std::vector<std::pair<uint64_t,Send>> sends;
 // Advances in 500 ms launcher updates for ms milliseconds.
 void go(uint64_t ms,bool vrchat,bool dlss,bool wanted,bool verified){for(uint64_t t=0;t<ms;t+=500){auto s=rule.tick(now,vrchat,dlss,wanted,verified);if(s!=Send::None)sends.push_back({now,s});now+=500;}}
 size_t count(Send s)const{size_t n=0;for(auto& x:sends)n+=x.second==s;return n;}
};
int main(){
 {Run r;r.go(10000,false,true,true,false);expect(r.sends.empty(),"VRChat not running: no sends");
  r.go(500,true,true,true,false);expect(r.sends.size()==1&&r.sends[0].second==Send::On,"VRChat starts in DLSS mode: one 'on'");
  r.go(30000,true,true,true,true);expect(r.sends.size()==1,"carrier present for 30 s: no resends (the radial toggle is not overridden)");}
 {Run r;r.go(500,true,false,false,false);expect(r.sends.size()==1&&r.sends[0].second==Send::Off,"VRChat starts in Original: one 'off'");
  r.go(30000,true,false,false,false);
  bool spaced3s=true;for(size_t k=1;k<r.sends.size();k++)spaced3s&=(r.sends[k].second==Send::Off&&r.sends[k].first-r.sends[k-1].first>=kOffStartupRetryMs);
  expect(spaced3s&&r.sends.size()==11,"Original startup (first 30 s): 'off' retried every 3 s ("+std::to_string(r.sends.size())+" sends)");
  r.sends.clear();r.go(30000,true,false,false,false);
  bool spaced15s=true;for(size_t k=1;k<r.sends.size();k++)spaced15s&=(r.sends[k].second==Send::Off&&r.sends[k].first-r.sends[k-1].first>=kOffSteadyRetryMs);
  expect(spaced15s&&r.sends.size()==2,"Original steady (after 30 s): 'off' retried every 15 s ("+std::to_string(r.sends.size())+" sends)");}
 {Run r;r.go(500,true,true,true,false);r.go(60000,true,true,true,true);
  expect(r.sends.size()==1&&r.sends[0].second==Send::On,"DLSS mode with verified carrier: zero resends (radial toggle preserved)");}
 {Run r;r.go(500,true,true,true,true);r.sends.clear();
  uint64_t gone=r.now;r.go(10000,true,true,true,false);
  expect(!r.sends.empty()&&r.sends[0].first-gone>=kMissingMs&&r.sends[0].first-gone<=kMissingMs+500,"carrier gone: 'on' about 2 s later ("+std::to_string(r.sends.empty()?0:r.sends[0].first-gone)+" ms)");
  bool spaced=r.count(Send::Off)==0;for(size_t k=1;k<r.sends.size();k++)spaced&=r.sends[k].first-r.sends[k-1].first>=kMissingMs;
  expect(spaced&&r.sends.size()>=4&&r.sends.size()<=5,"still missing: 'on' at most every 2 s ("+std::to_string(r.sends.size())+" in 10 s)");
  r.sends.clear();r.go(1500,true,true,true,false);r.go(10000,true,true,true,true);expect(r.sends.size()<=1,"carrier back: the resends stop");}
 {Run r;r.go(500,true,true,true,true);r.sends.clear();r.go(20000,true,true,false,false);expect(r.sends.empty(),"benchmark native phase or suite silence (not wanted): no sends");}
 {Run r;r.go(500,true,true,true,true);r.sends.clear();r.go(1500,true,true,true,false);r.rule.sent(r.now);uint64_t at=r.now;r.go(1500,true,true,true,false);
  expect(r.sends.empty(),"a send by the caller (mode change) restarts the 2 s wait");r.go(1000,true,true,true,false);expect(r.sends.size()==1&&r.sends[0].first-at>=kMissingMs,"then 'on' 2 s after it");}
 {Run r;r.go(500,true,true,true,true);r.go(500,false,true,true,false);r.sends.clear();r.go(500,true,true,true,false);expect(r.sends.size()==1&&r.sends[0].second==Send::On,"VRChat restarted: one 'on' at once");}
 printf(g_fail?"FAILED (%d)\n":"PASS enabled rule\n",g_fail);return g_fail?1:0;
}
