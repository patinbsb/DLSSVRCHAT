// v11 picture search: which part of VRChat's eye texture holds the picture.
//
// The first fps-v11 headset session (2026-11-07) showed that lowering SteamVR's resolution while
// VRChat runs does not give smaller eye textures. VRChat keeps its 2016x2240 textures and renders
// the smaller eye into their top-left corner (1196x1328, then 900x1000), submitting texture
// bounds; the compositor samples only that part. The fork and the bridge took the whole texture
// as the picture, so the carrier was never found where they looked.
//
// The bridge cannot read the submitted bounds, so it searches. While the eye decodes at the
// current size nothing changes. After kFailMs without a decoded frame it tries top-left
// rectangles, each for kDwellMs: the last verified size, then sizes near the launcher's hint
// (control.ini pictureHintWidth/Height: the eye size the launcher expects from the resolution it
// set), nearest first, then the whole texture. Unity scales both axes by one factor and truncates,
// so for a given width the height is known to within a pixel (and the other way round).
//
// Native-eye headset session 1 (2026-11-10, updates/native-eye/headset-session-1-report.md) added
// these rules. The old search stranded that session for three minutes:
//  - A size is verified only by decoded frames, and only by two of them with different stamped
//    times. VRChat leaves the old full-size picture around a lowered one, and its carrier can
//    still decode: that picture never advances, so it is never adopted. (The old code also called
//    a new texture size verified for kFailMs without any decode.)
//  - A verified size whose frames stop advancing for kStaleMs starts a search too (the stale
//    full-size picture again, at ratios where the lowered picture does not damage it). A VRChat
//    stall shorter than that changes nothing: the same frame still decodes.
//  - Every failed cycle widens the window around the hint (3, 8, 16 px), and waits at the last
//    verified size, not the whole texture. Within a cycle the last verified size is tried again
//    after every kRevisit candidates (frames that resume there are found in well under a second),
//    unless it decoded without advancing in this cycle (the stale picture).
//  - native-eye-3: a hint change restarts a search under way (a lever release clears the hint mid-search).
//  - A decode that fails only because the header's eye size differs from the candidate names the
//    real size: suggest() tries it next (the session lost 4.4 s to a candidate 1 px too wide).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
namespace d2picture {
constexpr uint64_t kFailMs=250,kDwellMs=40,kConfirmMs=150,kStaleMs=1000,kPauseMs=1000;
constexpr unsigned kMinSide=256;   // the bridge's smallest eye
constexpr int kRevisit=4;
constexpr int kRadius[3]={3,8,16}; // window around the hint by failed cycles (about 0.8, 2 and 4 s a cycle)
struct Size {unsigned w=0,h=0;bool operator==(const Size& o)const{return w==o.w&&h==o.h;}};
// Top-left pictures for a texW x texH texture: the last verified size, then nearest the hint first,
// the whole texture last.
inline std::vector<Size> candidates(unsigned texW,unsigned texH,unsigned hintW,unsigned hintH,int radius=kRadius[0],Size good={}){
 std::vector<Size> out;
 auto add=[&](long w,long h){if(w<long(kMinSide)||h<long(kMinSide)||w>long(texW)||h>long(texH))return;Size s{unsigned(w),unsigned(h)};if(std::find(out.begin(),out.end(),s)==out.end())out.push_back(s);};
 if(good.w&&good.h)add(good.w,good.h);
 if(hintW&&hintH&&(hintW<texW||hintH<texH)){
  add(hintW,hintH);
  for(int r=0;r<=radius;r++)for(int sign:{1,-1}){
   if(r==0&&sign<0)continue;
   const long w=long(hintW)+sign*r,h=long(hintH)+sign*r;
   const long hw=long(std::floor(double(texH)*double(w)/texW)),wh=long(std::floor(double(texW)*double(h)/texH));
   for(int k:{0,1,-1}){add(w,hw+k);add(wh+k,h);}
  }
 }
 add(texW,texH);
 return out;
}
struct State {
 unsigned texW=0,texH=0,hintW=0,hintH=0;Size current,good,suggested;
 uint64_t okAt=0,progressAt=0,tryAt=0,pauseUntil=0,dwell=kDwellMs;int index=-1;std::vector<Size> list;
 unsigned cycles=0;       // failed search cycles since a size was last verified
 uint32_t lastTime=0,candTime=0;bool haveTime=false,candSeen=false;
 bool staleGood=false;    // this cycle: the last verified size decoded without advancing
 bool missed=false;       // a cycle just ended without a picture (the bridge takes one evidence capture and clears it)
 bool searching()const{return index>=0;}
 Size rest()const{return good.w?good:Size{texW,texH};}
 void begin(uint64_t now,Size s){tryAt=now;dwell=kDwellMs;current=s;candSeen=false;}
 // Once per eye and tick, before the decode is set up: the picture to decode now.
 Size step(uint64_t now,unsigned tw,unsigned th,unsigned hw,unsigned hh){
  if(tw!=texW||th!=texH){texW=tw;texH=th;current={tw,th};good={};okAt=progressAt=now;index=-1;pauseUntil=0;cycles=0;candSeen=false;}
  if(hw!=hintW||hh!=hintH){hintW=hw;hintH=hh;pauseUntil=0;cycles=0;   // a new hint: no pause before the next cycle, narrow window again
   // native-eye-3: a search under way restarts with the new hint's candidates at once. A lever release clears the hint while
   // the search walks ~100 candidates around the old one; the full-size picture (the whole texture, tried last) then took up
   // to 3 s to verify (tests/lever_picture_test.cpp, release case).
   if(index>=0){index=-1;okAt=0;candSeen=false;}}
  if(index<0){
   if(now-okAt<kFailMs&&now-progressAt<kStaleMs)return current;
   if(now<pauseUntil)return current;
   {auto base=candidates(texW,texH,hintW,hintH,kRadius[std::min(cycles,2u)],good);list.clear();
    for(size_t n=0;n<base.size();n++){if(good.w&&n>1&&(n-1)%kRevisit==0&&!(base[n]==good))list.push_back(good);list.push_back(base[n]);}}
   index=0;suggested={};staleGood=false;begin(now,list[0]);return current;
  }
  if(now-tryAt<dwell)return current;
  if(candSeen&&current==good)staleGood=true;
  do index++;while(staleGood&&index<int(list.size())&&list[size_t(index)]==good);
  if(index>=int(list.size())){index=-1;cycles++;missed=true;pauseUntil=now+kPauseMs;current=rest();candSeen=false;return current;}
  begin(now,list[size_t(index)]);return current;
 }
 // A frame of this size decoded (its metadata passed); time is its stamped time (any bit pattern
 // that changes with every app frame).
 void decoded(uint64_t now,unsigned w,unsigned h,uint32_t time){
  if(w!=current.w||h!=current.h)return;
  if(index<0){
   okAt=now;if(!haveTime||time!=lastTime){haveTime=true;lastTime=time;progressAt=now;if(good==current)cycles=0;}
   if(good==current)return;
   if(!candSeen){candSeen=true;candTime=time;}else if(time!=candTime){good=current;cycles=0;}   // (start, or a new texture: the whole texture)
   return;
  }
  if(!candSeen){candSeen=true;candTime=time;dwell=std::max(dwell,now-tryAt+kConfirmMs);return;}
  if(time==candTime)return;
  good=current;index=-1;okAt=progressAt=now;haveTime=true;lastTime=time;cycles=0;
 }
 // A decode at the current candidate failed only on the eye size in its header: try that size next.
 void suggest(uint64_t now,unsigned fromW,unsigned fromH,unsigned w,unsigned h){
  Size s{w,h};if(index<0||fromW!=current.w||fromH!=current.h||w<kMinSide||h<kMinSide||w>texW||h>texH||s==current||s==suggested)return;
  suggested=s;list.insert(list.begin()+index+1,s);dwell=std::min<uint64_t>(dwell,now-tryAt);
 }
 // (Advancing frames, not only decoding ones: while a search pauses at the last verified size, a stale picture of
 // that size still decodes.)
 bool verified(uint64_t now)const{return index<0&&good.w&&good==current&&now-okAt<kFailMs&&now-progressAt<kStaleMs;}
};
}
