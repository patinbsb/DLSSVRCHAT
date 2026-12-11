// Recovery test for the resolution lever (src/resolution.h d2res::Lever), the bridge's picture search
// (src/picture.h) and the launcher's stream selection (src/launcher_status.h), without a GPU or SteamVR.
//
// Native-eye headset session 1 (updates/native-eye/headset-session-1-report.md) ended in three dead
// minutes. This model has what that session had: VRChat keeps its 2016x2240 texture and draws a
// lowered eye into its corner about a second after SteamVR's resolution changes; the old full-size
// picture stays around it and its carrier still decodes, with a stamped time that never advances;
// the uploaded avatar writes nothing at an odd eye width; a menu can hide the avatar's data for a
// while. "old" runs the search and lever rules of commit 3eda063 (tests/picture_v11_old.h and the
// lever copied below) and must strand; the current rules must not.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <string>
#include "../src/resolution.h"
#include "../src/picture.h"
#include "../src/launcher_status.h"
#include "picture_v11_old.h"
namespace {
constexpr unsigned kTexW=2016,kTexH=2240;
constexpr uint64_t kTick=7,kReadDelay=14,kFrameMs=14,kApplyMs=1000,kLauncherMs=500;
struct World {
 unsigned texW=kTexW,texH=kTexH;
 bool oddOk=false;        // the avatar writes at odd widths (the next upload)
 bool staleClean=true;    // the old full-size picture around a lowered one still decodes
 int offW=0;              // VRChat's eye against floor(native x sqrt(fraction)), in pixels of width
 uint64_t silentFrom=0,silentTo=0; // the avatar's data is hidden (a menu)
 uint64_t silentEvery=0,silentFor=0; // and again every so often
 uint64_t wantOffFrom=0,wantOffTo=0; // the launcher does not want the lever (a benchmark's native phase)
 double silentBelow=0;    // the avatar's data is missing below this fraction (a step whose picture cannot be found)
 int scale=4;             // the launcher's scale index (d2res::kRatio; 4 = 2x, 5 = 2.5x, 6 = 3x)
 double floor=0;          // SteamVR's smallest supersample scale (0.2 live): a smaller request gives this
 int floorOffW=0;         // VRChat's eye at the floor against floor(native x sqrt(0.2)) (-1 live: 900, not 901)
 double leverFloor=.05;   // what the lever is told the floor is (d2res::Lever::minFraction; the launcher passes 0.2)
 int scale2=-1;uint64_t scaleAt=0; // the slider moves to scale2 this long after the first lowering (-1: never)
 double fraction=1,pending=1;uint64_t pendingAt=0;bool stale=false;
 void apply(uint64_t now,double f){pending=std::max(f,floor);pendingAt=now+kApplyMs;}
 void advance(uint64_t now){if(pendingAt&&now>=pendingAt){if(pending<fraction)stale=true;if(pending>=.999)stale=false;fraction=pending;pendingAt=0;}}
 unsigned w()const{if(fraction>=.999)return texW;return unsigned(std::floor(texW*std::sqrt(fraction)+1e-6))+offW+(floor>0&&fraction<=floor+1e-9?floorOffW:0);}
 unsigned h()const{if(fraction>=.999)return texH;return unsigned(std::floor(double(texH)*w()/texW));}
 bool writing(uint64_t now)const{return !(now>=silentFrom&&now<silentTo)&&!(silentEvery&&now%silentEvery<silentFor)&&(oddOk||!(w()&1))&&fraction>=silentBelow;}
 // 0 clean (time), 3 header size mismatch (the header's size in hw, hh), 1 nothing.
 int decode(uint64_t now,unsigned cw,unsigned ch,uint32_t& time,unsigned& hw,unsigned& hh)const{
  if(cw==w()&&ch==h()&&writing(now)){time=uint32_t(now/kFrameMs)+1000;return 0;}
  if(stale&&staleClean&&cw==texW&&ch==texH){time=7;return 0;}
  if(writing(now)&&std::abs(long(cw)-long(w()))<=1&&std::abs(long(ch)-long(h()))<=3){hw=w();hh=h();return 3;}
  return 1;
 }
};
struct Read {uint64_t at;unsigned w,h;};
struct Result {unsigned liveW=0,liveH=0;bool found()const{return verified&&obsW==liveW&&obsH==liveH;}bool lowered=false,latched=false,verified=false;unsigned obsW=0,obsH=0;int steps=0,releases=0,fallbacks=0,corrections=0,nudges=0;uint64_t verifiedAt=0,lastStepAt=0,lastLowerAt=0,foundAfterLowerAt=0,firstReleaseAt=0,firstLoweredFoundAt=0,firstVerifiedAt=0,firstLowerAt=0,reverifiedAt=0;int waitCarrier=0;double fraction=1;uint64_t scaleMovedAt=0;};
// The lever of commit 3eda063 (launcher_fps.h ResolutionControl::tick), with the hint it wrote.
struct OldLever {
 bool lowered=false;double fraction=1,openFraction=1;uint64_t changedAt=0;int hintW=0,hintH=0;
 bool step(uint64_t now,const d2res::Target& t,int obsW,int obsH,bool verified){
  if(!lowered){if(obsW<=0)return false;double need=std::max(double(t.eyeW)/obsW,double(t.eyeH)/obsH);if(need>=.99)return false;lowered=true;hintW=t.eyeW;hintH=t.eyeH;fraction=openFraction=need*need;changedAt=now;return true;}
  hintW=t.eyeW;hintH=t.eyeH;if(now-changedAt<3000)return false;if(!verified||obsW<=0)return false;
  double next=std::max(d2res::nextFraction(fraction,obsW,obsH,t),openFraction*.85);if(std::abs(next/fraction-1)<.01)next=fraction;if(next!=fraction){fraction=next;changedAt=now;return true;}return false;
 }
};
template<class Picture,class Decoded> Result run(World world,bool old,uint64_t seconds,Picture& picture,Decoded decoded,uint64_t userUnlatchAt=0){
 Result r;d2res::Lever lever;lever.minFraction=world.leverFloor;OldLever oldLever;auto t=d2res::targetNative(world.scale,int(world.texW),int(world.texH));uint64_t scaleMoved=0;std::deque<Read> reads;unsigned hintW=0,hintH=0;
 for(uint64_t now=1000;now<1000+seconds*1000;now+=kTick){
  world.advance(now);
  auto p=picture.step(now,world.texW,world.texH,hintW,hintH);
  while(!reads.empty()&&now-reads.front().at>=kReadDelay){auto q=reads.front();reads.pop_front();uint32_t time=0;unsigned hw=0,hh=0;int code=world.decode(q.at,q.w,q.h,time,hw,hh);decoded(now,q,code,time,hw,hh);}
  reads.push_back({now,p.w,p.h});
  bool verified=old?picture.verified(now):(picture.verified(now)&&p.w==picture.current.w);
  if(verified&&!r.verified)r.verifiedAt=now;if(verified&&!r.firstVerifiedAt)r.firstVerifiedAt=now;
  if(r.firstReleaseAt&&!r.reverifiedAt&&world.fraction>=.999&&verified&&p.w==world.texW)r.reverifiedAt=now; /* full size verified again after the first release */r.verified=verified;r.obsW=p.w;r.obsH=p.h;r.liveW=world.w();r.liveH=world.h();if(!r.firstLoweredFoundAt&&r.found()&&r.liveW<world.texW)r.firstLoweredFoundAt=now;if(r.lastLowerAt&&!r.foundAfterLowerAt&&r.found()&&r.liveW<world.texW)r.foundAfterLowerAt=now;
  if(world.scale2>=0&&!scaleMoved&&r.firstLowerAt&&now>=r.firstLowerAt+world.scaleAt){scaleMoved=now;t=d2res::targetNative(world.scale2,int(world.texW),int(world.texH));r.scaleMovedAt=now;}
  if((now-1000)%kLauncherMs<kTick){
   if(old){if(oldLever.step(now,t,int(p.w),int(p.h),verified)){world.apply(now,oldLever.fraction);r.steps++;r.lastStepAt=now;}hintW=unsigned(oldLever.hintW);hintH=unsigned(oldLever.hintH);r.lowered=oldLever.lowered;r.fraction=oldLever.fraction;}
   else{
    if(userUnlatchAt&&now>=userUnlatchAt){userUnlatchAt=0;lever.unlatch();}
    auto act=lever.step(now,!(now>=world.wantOffFrom&&now<world.wantOffTo),t,int(p.w),int(p.h),verified);
    if(act==d2res::Lever::Lower){r.lastLowerAt=now;if(!r.firstLowerAt)r.firstLowerAt=now;r.foundAfterLowerAt=0;}if(act==d2res::Lever::WaitCarrier)r.waitCarrier++;
    if(d2res::Lever::changes(act)){world.apply(now,act==d2res::Lever::Release||act==d2res::Lever::Restore?1.:lever.fraction);r.steps++;r.lastStepAt=now;if(act==d2res::Lever::Release){r.releases++;if(!r.firstReleaseAt)r.firstReleaseAt=now;}if(act==d2res::Lever::Fallback)r.fallbacks++;if(act==d2res::Lever::Nudge)r.nudges++;if(act==d2res::Lever::Correct)r.corrections++;}
    hintW=unsigned(lever.expectedW());hintH=unsigned(lever.expectedH());r.lowered=lever.lowered;r.latched=lever.latched;r.fraction=lever.fraction;}
  }
 }
 return r;
}
Result runNew(const World& w,uint64_t seconds,uint64_t unlatchAt=0){d2picture::State s;return run(w,false,seconds,s,[&](uint64_t now,const Read& q,int code,uint32_t time,unsigned hw,unsigned hh){if(code==0)s.decoded(now,q.w,q.h,time);else if(code==3)s.suggest(now,q.w,q.h,hw,hh);},unlatchAt);}
Result runOld(const World& w,uint64_t seconds){d2picture_old::State s;return run(w,true,seconds,s,[&](uint64_t now,const Read& q,int code,uint32_t,unsigned,unsigned){if(code==0)s.decoded(now,q.w,q.h);});}
int fails=0;
void expect(bool ok,const char* what){printf("  %s %s\n",ok?"ok  ":"FAIL",what);if(!ok)fails++;}
void show(const char* name,const Result& r){printf("%s: lowered %d latched %d fraction %.4f VRChat draws %ux%u, bridge at %ux%u verified %d (since %.1f s) steps %d corrections %d fallbacks %d nudges %d releases %d\n",name,r.lowered,r.latched,r.fraction,r.liveW,r.liveH,r.obsW,r.obsH,r.verified,r.verifiedAt/1000.-1,r.steps,r.corrections,r.fallbacks,r.nudges,r.releases);}
}
int main(){
 {// 1. Headset session 1: a menu hides the avatar's data for 2 s at 20 s; the stale full-size picture still decodes.
  World w;w.silentFrom=21000;w.silentTo=23000;
  auto o=runOld(w,90);show("session-1 old rules",o);
  expect(!o.found()&&o.lowered,"old rules strand the session (lowered, VRChat's picture not found) as the headset did");
  expect((unsigned(std::floor(kTexW*std::sqrt(o.fraction)))&1)==1,"old rules end at an odd eye width, where the avatar writes nothing");
  auto n=runNew(w,90);show("session-1 new rules",n);
  expect(n.found()&&n.lowered&&n.obsW==1008&&n.obsH==1120,"new rules end verified at 1008x1120");
  expect(n.steps==1&&n.releases==0,"new rules take the one lowering step and no other");}
 {// 2. The lowering lands on an odd width with the uploaded avatar: nothing to find until the lever nudges.
  World w;w.offW=-1;auto n=runNew(w,40);show("odd width, uploaded avatar",n);
  expect(n.nudges==1&&n.releases==0&&n.found()&&n.lowered&&n.obsW==1008,"one nudge to an even width, found there");
  expect(n.firstLoweredFoundAt-n.firstLowerAt<=17000,"found within 17 s of the lowering");
  // Nothing is ever written at a lowered size (not the avatar's native state, or a size the search cannot reach).
  World none;none.silentBelow=.999;auto r=runNew(none,40);show("nothing at any lowered size",r);
  expect(r.nudges==1&&r.releases==1&&!r.lowered&&r.latched,"nudged, then released once and latched");
  expect(r.found()&&r.obsW==kTexW,"the user's resolution is back and its picture verified");
  printf("release at %.2f s after the lowering\n",(r.firstReleaseAt-r.firstLowerAt)/1000.);/* lowering to nudge 14 s, nudge to release 14 s (the lever waits 3 s to settle, then 10 s without a verified picture, plus tick and search phase) */
  expect(r.firstReleaseAt-r.firstLowerAt<=28500,"released within 28.5 s of the lowering");
  auto later=runNew(none,160);show("nothing at any lowered size, 160 s",later);
  expect(later.releases==3&&later.latched,"two retries by itself, then latched for good (three releases)");
  w.oddOk=true;auto fixed=runNew(w,40);show("odd width, avatar that writes odd widths",fixed);
  expect(fixed.found()&&fixed.lowered&&fixed.obsW==1007&&fixed.releases==0,"found at 1007 px with the next avatar");}
 {// 3. The eye lands 5 px off the hint: outside the first window (3 px), inside the second (8 px).
  World w;w.offW=-6;auto n=runNew(w,40);show("5 px off the hint",n);
  expect(n.found()&&n.lowered&&n.releases==0,"found by the widened search, no release");
  expect(n.firstLoweredFoundAt&&n.firstLoweredFoundAt-n.firstLowerAt<=9000,"found within 9 s of the lowering");}
 {// 4. 12 px too wide: found in the third window; the correction's picture cannot be found, and the lever goes
  // back to the step the picture was found at and stays there.
  World w;w.offW=12;w.silentBelow=.249;auto n=runNew(w,60);show("correction that loses the picture",n);
  expect(n.found()&&n.lowered&&n.releases==0&&n.obsW==1020,"ends verified and lowered at the first step's 1020 px");
  expect(n.corrections==1&&n.fallbacks==1&&n.steps==3,"one correction, one fallback, then no more steps");
  World far;far.offW=40;auto f=runNew(far,40);show("40 px off the hint",f);
  expect(f.releases==1&&f.found()&&f.obsW==kTexW,"outside every window: released, the user's resolution back");}
 {// 5. The avatar is silent for 5 s (shorter than the timeout) and for 20 s (longer).
  World w;w.silentFrom=21000;w.silentTo=26000;w.staleClean=false;auto n=runNew(w,40);show("silent 5 s",n);
  expect(n.found()&&n.lowered&&n.steps==1&&n.obsW==1008,"no lever step; verified again after the avatar resumes");
  expect(n.verifiedAt<=26000+1500,"verified within 1.5 s of the avatar resuming");
  w.silentTo=41000;auto m=runNew(w,90);show("silent 20 s",m);
  expect(m.releases==1,"released once");
  expect(m.found()&&m.lowered&&m.obsW==1008,"lowered again by itself after 20 s of a verified picture");}
 {// 5b. The avatar resumes at any moment of a search cycle: how long until the picture is verified again.
  uint64_t worst=0;for(uint64_t to=22000;to<30000;to+=77){World w;w.silentFrom=21000;w.silentTo=to;w.staleClean=(to/77)%2==0;auto n=runNew(w,(to+4000)/1000);if(!n.found())worst=99999;else worst=std::max(worst,n.verifiedAt-to);}
  printf("avatar resumes anywhere in a cycle (104 phases over 8 s, before the lever's timeout, with and without a stale picture): verified again after at most %.2f s\n",worst/1000.);
  expect(worst<=1500,"verified within 1.5 s of the avatar resuming, at every phase");
  // Three long silences, each followed by a lowering that works: the lever must not stay released.
  World w;w.silentEvery=80000;w.silentFor=20000;w.staleClean=false;auto n=runNew(w,300);show("three silences of 20 s, 80 s apart",n);
  expect(n.releases>=3&&n.lowered&&n.found(),"released each time and lowered again each time");}
 {// 5c. The benchmark: native phases (lever not wanted) and DLSS phases (14 s to settle, then 15 s recorded).
  World w;w.wantOffFrom=1000;w.wantOffTo=24000;auto a=runNew(w,38);w.wantOffFrom=30000;w.wantOffTo=53000;auto b=runNew(w,90);show("benchmark phases",b);
  expect(a.foundAfterLowerAt&&a.foundAfterLowerAt-24000<=14000,"first DLSS phase: lowered picture verified within the 14 s settle");
  expect(b.foundAfterLowerAt&&b.foundAfterLowerAt-53000<=14000&&b.releases==0,"a later DLSS phase after a native phase: verified within the 14 s settle");
  // native-eye-3: the benchmark's native phases also send DLSSFLOW3Enabled false, so the carrier is absent until the DLSS phase
  // starts (and 0.3 s more for OSC and the avatar). The lever then arms (3 s verified) before it lowers: still inside the settle.
  World s;s.wantOffFrom=30000;s.wantOffTo=53000;s.silentFrom=30000;s.silentTo=53300;auto c=runNew(s,90);show("benchmark phases, carrier off in the native phase",c);
  expect(c.foundAfterLowerAt&&c.foundAfterLowerAt-53000<=14000&&c.releases==0,"after a native phase with the avatar off: lowered picture verified within the 14 s settle");}
 {// 6. A released lever lowers again when the user changes something.
  World w;w.silentBelow=.999;auto n=runNew(w,42,36000);show("user change after release",n);
  expect(n.releases==1&&n.steps==4&&n.lowered,"a user change lets a released lever lower again");}
 {// 7. The launcher's stream selection: dead streams keep their last values (the final status.json of session 1).
  std::wstring state=L"{\"streams\":[{\"key\":768,\"statusAgeMs\":180000,\"eye\":0,\"eyeWidth\":1008,\"eyeHeight\":1120,\"pictureVerified\":true},"
   L"{\"key\":1280,\"statusAgeMs\":3,\"eye\":0,\"eyeWidth\":2016,\"eyeHeight\":2240,\"pictureVerified\":false},{\"key\":1536,\"statusAgeMs\":0,\"eye\":1,\"eyeWidth\":930,\"eyeHeight\":1033,\"pictureVerified\":true}]}";
  auto e=leverEye(state);expect(liveStreams(state).size()==2,"a stream not drawn for three minutes is not live");
  expect(e.w==930&&e.h==1033&&e.verified,"the lever is fed the live, verified picture");
  std::wstring oldBridge=L"{\"streams\":[{\"key\":1,\"eye\":0,\"eyeWidth\":1008,\"eyeHeight\":1120,\"pictureVerified\":true}]}";
  expect(leverEye(oldBridge).w==1008,"a bridge without statusAgeMs still feeds the lever");}
 {// 8. Native-eye headset session 2: VRChat's eye texture exists while the avatar has not loaded (loading screen). The lever lowered
  // 0.1 s after the first texture with nothing verified. Now: no lowering before a verified full-size picture has held for 3 s.
  World a;a.silentFrom=0;a.silentTo=16000; // the carrier appears 15 s after the run starts
  auto n=runNew(a,60);show("carrier absent for 15 s",n);
  expect(n.firstLowerAt>=16000,"no lowering while no carrier exists");
  expect(n.firstVerifiedAt>=16000&&n.firstLowerAt>=n.firstVerifiedAt+3000,"first lowering 3 s after the full-size picture first verifies");
  expect(n.waitCarrier>0,"the lever reports wait-carrier meanwhile");
  expect(n.found()&&n.lowered&&n.obsW==1008&&n.releases==0&&n.steps==1,"then lowering succeeds, verified at 1008x1120, one step");
  // The avatar flickers: verified for under 3 s at a time never arms the lever.
  World flick;flick.silentEvery=5000;flick.silentFor=2500;auto f=runNew(flick,60);show("carrier flickering (2.5 s of every 5 s)",f);
  expect(f.firstLowerAt==0&&f.steps==0,"a picture that never holds 3 s never arms the lever");
  // (b) No carrier at the lowered size; the release must be followed by a verified full-size picture within 1 s of taking effect.
  // The release takes effect kApplyMs after the lever's step. The delay to a verified full-size picture depends on where the bridge's
  // search is at that moment, so the carrier's first appearance is shifted by 0..4.8 s in 0.3 s steps to sweep the phase.
  for(int stale=0;stale<2;stale++){
   uint64_t worst=0;bool all=true;
   for(uint64_t shift=0;shift<=4800;shift+=300){
    World b;b.silentBelow=.999;b.staleClean=stale==0;b.silentFrom=0;b.silentTo=shift?1000+shift:0;auto r=runNew(b,50);
    if(shift==0)show(stale==0?"no carrier lowered, stale picture decodes":"no carrier lowered, no stale picture",r);
    if(!(r.releases==1&&r.reverifiedAt>0&&r.latched&&!r.lowered)){all=false;continue;}
    worst=std::max(worst,r.reverifiedAt-(r.firstReleaseAt+kApplyMs));}
   printf("full size verified again after the release took effect: worst case %.3f s over 17 phases (%s)\n",worst/1000.,stale==0?"stale picture around":"no stale picture");
   expect(all,"every phase: released once, full size verified again, a real latch (the full-size carrier was seen after the release)");
   // native-eye-3: src/picture.h restarts a search under way when the hint changes. Before, it kept walking the ~100 candidates
   // around the old hint after a release cleared it, and full size took up to 2.96 s to verify with a stale picture around.
   expect(worst<=1000,"full size re-verified within 1 s of the release taking effect");}
  // (c) The avatar is silent for the whole run: nothing is lowered, nothing latches.
  World c;c.silentFrom=0;c.silentTo=100000000;auto q=runNew(c,150);show("avatar silent the whole run",q);
  expect(q.steps==0&&!q.lowered&&!q.latched&&q.releases==0&&q.firstLowerAt==0,"never lowers, never latches");
  // (c2) Lowered fine, then the avatar goes silent at every size (toggled off, world change): the release finds no full-size carrier
  // either, so it must not latch (the lowered size is not to blame); when the avatar returns the lever lowers again.
  World g;g.silentFrom=30000;g.silentTo=100000;auto gone=runNew(g,95);show("lowered, then silent at every size",gone);
  expect(gone.releases==1&&!gone.lowered&&!gone.latched,"released once, not latched: waits for a verified full-size picture");
  auto back=runNew(g,135);show("... and the avatar returns",back);
  expect(back.releases==1&&back.lowered&&back.found()&&back.obsW==1008,"lowered again once the avatar returns");
  // (d) An avatar that writes odd widths needs no nudge.
  World d;d.oddOk=true;d.offW=-1;auto o=runNew(d,40);show("odd width, avatar that writes odd widths (d)",o);
  expect(o.nudges==0&&o.releases==0&&o.steps==1&&o.found()&&o.lowered&&o.obsW==1007,"no nudge, one step, found at 1007 px");}
 {// 9. launcher_status.h: a stream with a nested alphaPicture object, and fields after it.
  std::wstring state=L"{\"tick\":1,\"streams\":[{\"key\":1,\"eye\":0,\"alphaPicture\":{\"carrierFrac\":0.625,\"levels\":[1,2]},\"statusAgeMs\":42,\"eyeWidth\":1008,\"eyeHeight\":1120,\"pictureVerified\":true},"
   L"{\"key\":2,\"statusAgeMs\":9000,\"eye\":1,\"eyeWidth\":2016,\"eyeHeight\":2240,\"pictureVerified\":true}],\"other\":{\"a\":1}}";
  auto e=leverEye(state);expect(streamObjects(state).size()==2&&liveStreams(state).size()==1,"nested objects do not cut a stream short");
  expect(e.w==1008&&e.h==1120&&e.verified&&e.statusAgeMs==42&&std::abs(e.carrierFrac-0.625)<1e-9,"statusAgeMs and carrierFrac are read");
  std::wstring plain=L"{\"streams\":[{\"key\":1,\"eyeWidth\":10,\"eyeHeight\":10,\"pictureVerified\":true}]}";
  auto p=leverEye(plain);expect(p.statusAgeMs==-1&&p.carrierFrac==-1,"missing fields read as -1");}
 {// 10. dlssflow3-16 headset session of 2026-11-21: at 3x (scale 6) and 2.5x the lever never locked (lower, waiting, nudge,
  // release, every ~45 s); VRChat's eye was about 8 px wider than floor(native x sqrt(f)), the hint odd. Diagnostic first.
  for(int sc:{4,5,6})for(int off:{0,8}){World w;w.scale=sc;w.offW=off;auto r=runNew(w,120);char name[96];snprintf(name,sizeof name,"scale %d, VRChat %+d px wide",sc,off);show(name,r);}}
 {// 11. The cause of 10: SteamVR applies no scale below 0.2 (VRChat drew 900x1000 for the 3x request, from the session's raw
  // capture). A lever that does not know the floor reproduces the headset: it never finds the picture and releases. Told the
  // floor (the launcher passes it), it asks for 0.2, hints at that picture, and locks as 2x does.
  for(int sc:{5,6}){World w;w.scale=sc;w.floor=.2;w.floorOffW=-1;
   auto o=runNew(w,120);show(sc==5?"2.5x, SteamVR floor, lever unaware":"3x, SteamVR floor, lever unaware",o);
   expect(o.releases>0&&o.firstLoweredFoundAt==0,"the headset cycle: never found below full size, released");
   w.leverFloor=.2;auto n=runNew(w,120);show(sc==5?"2.5x, SteamVR floor, lever told":"3x, SteamVR floor, lever told",n);
   expect(n.found()&&n.lowered&&n.obsW==900&&n.obsH==1000&&n.releases==0&&n.nudges==0,"found at 900x1000, no nudge, no release");
   expect(n.firstLoweredFoundAt&&n.firstLoweredFoundAt-n.firstLowerAt<=6000,"within 6 s of the lowering");}
  World two;two.floor=.2;two.leverFloor=.2;auto t2=runNew(two,60);show("2x, floor known (unchanged)",t2);
  expect(t2.found()&&t2.obsW==1008&&t2.steps==1,"2x is unchanged: one step, 1008x1120");}
 {// 12. The slow 2x start of 2026-11-21 03:46:38: lowered for 2.5x, the slider moves to 2x 0.5 s later. The lever moves to the 2x
  // fraction at once and finds 1008x1120 a few seconds later; before, it waited out the 2.5x step (about 50 s on the headset).
  for(double fl:{.05,.2}){World w;w.scale=5;w.scale2=4;w.scaleAt=500;w.floor=.2;w.floorOffW=-1;w.leverFloor=fl;auto n=runNew(w,90);
   show(fl<.1?"2.5x then 2x at once, lever unaware of the floor":"2.5x then 2x at once, lever told the floor",n);
   expect(n.found()&&n.obsW==1008&&n.obsH==1120&&n.releases==0,"found at 1008x1120, no release");
   expect(n.foundAfterLowerAt==0||n.foundAfterLowerAt-n.scaleMovedAt<=8000,"DLSS-ready within 8 s of the slider move");}
  World down;down.scale=4;down.scale2=6;down.scaleAt=8000;down.floor=.2;down.floorOffW=-1;down.leverFloor=.2;auto d=runNew(down,90);show("2x, then 3x after 8 s (floor known)",d);
  expect(d.found()&&d.obsW==900&&d.obsH==1000&&d.releases==0,"moves down to the floor picture, 900x1000, no release");}
 {// 13. (Block 5 item 5) contactsText skips the eye -1 placeholder and reads the live eye stream.
  const std::wstring state=L"{\"streams\":[{\"eye\":-1,\"carrierWireVersion\":0,\"contactSelf\":0},{\"eye\":0,\"statusAgeMs\":10,\"carrierWireVersion\":3,\"contactSelf\":4,\"contactHeads\":1,\"contactTorsos\":2,\"contactFrames\":100,\"contactSetChanges\":96}]}";
  expect(contactsText(state)==L"Contacts (eye 0): own 4, other players' heads 1, torsos 2; set changes per frame 0.96","contacts line from the live eye 0 stream");
  expect(contactsText(L"{\"streams\":[{\"eye\":-1,\"contactSelf\":0}]}").empty(),"no contacts line from a placeholder alone");}
 {// 14. (dlssflow4-4) A world load stops the bridge's stream (observed 0x0) while lowered: the lever waits and does not
  // release (headset 2026-12-03 12:09:54 released after 10 s and kept DLSS off for about 55 s). A dead stream still releases.
  d2res::Target t=d2res::targetNative(4);
  auto lowered=[&](d2res::Lever& lv,uint64_t& now){lv=d2res::Lever{};for(;now<4000;now+=500)lv.step(now,true,t,2016,2240,true);lv.step(now,true,t,2016,2240,true);now+=500;
   for(uint64_t end=now+5000;now<end;now+=500)lv.step(now,true,t,1008,1120,true);};
  d2res::Lever lv;uint64_t now=0;lowered(lv,now);
  int releases=0;for(uint64_t end=now+20000;now<end;now+=500)if(lv.step(now,true,t,0,0,false)==d2res::Lever::Release)releases++;
  for(uint64_t end=now+3000;now<end;now+=500)if(lv.step(now,true,t,1008,1120,true)==d2res::Lever::Release)releases++;
  expect(releases==0&&lv.lowered&&!lv.latched,"20 s without a stream (world load): no release, still lowered");
  lowered(lv,now=0);releases=0;for(uint64_t end=now+90000;now<end;now+=500)if(lv.step(now,true,t,0,0,false)==d2res::Lever::Release)releases++;
  expect(releases==1&&!lv.lowered,"a stream dead for 90 s still releases once (back at full size)");}
 {// 15. Non-Index headset portability: Valve Index default preserved, Bigscreen Beyond (2560x2560) and Quest 3 (2064x2208)
  // compute even D4N1-valid lowered targets and converge cleanly.
  auto idxT=d2res::targetNative(4);
  d2::Geometry g{};
  expect(idxT.eyeW==1008&&idxT.eyeH==1120&&d2::geometry(idxT.eyeW,idxT.eyeH,g),"Index default 2.0x = 1008x1120, D4N1-valid");
  auto tinyT=d2res::targetNative(7,300,100);
  expect((tinyT.eyeW&1)==0&&(tinyT.eyeH&1)==0&&tinyT.eyeW>=256&&tinyT.eyeH>=64&&d2::geometry(tinyT.eyeW,tinyT.eyeH,g),"tiny target steps up to even D4N1-valid size");
  World bsb;bsb.texW=2560;bsb.texH=2560;
  auto bsbT=d2res::targetNative(4,2560,2560);
  expect(bsbT.eyeW==1280&&bsbT.eyeH==1280&&d2::geometry(bsbT.eyeW,bsbT.eyeH,g),"Bigscreen Beyond 2.0x = 1280x1280, D4N1-valid");
  auto bsbRes=runNew(bsb,40);show("Bigscreen Beyond 2560x2560",bsbRes);
  expect(bsbRes.found()&&bsbRes.lowered&&bsbRes.obsW==1280&&bsbRes.obsH==1280&&bsbRes.releases==0,"Bigscreen Beyond converges cleanly to 1280x1280");
  World q3;q3.texW=2064;q3.texH=2208;
  auto q3T=d2res::targetNative(4,2064,2208);
  expect(q3T.eyeW==1032&&q3T.eyeH==1104&&d2::geometry(q3T.eyeW,q3T.eyeH,g),"Quest 3 2.0x = 1032x1104, D4N1-valid");
  auto q3Res=runNew(q3,40);show("Quest 3 2064x2208",q3Res);
  expect(q3Res.found()&&q3Res.lowered&&q3Res.obsW==1032&&q3Res.obsH==1104&&q3Res.releases==0,"Quest 3 converges cleanly to 1032x1104");}
 printf(fails?"FAILED: %d\n":"PASS\n",fails);return fails?1:0;
}
