// Resolution lever: VRChat's eye picture is 1/ratio of the headset's per axis (its own render is the DLSS input), and
// the fork's proxy factor brings the presented output back to the headset's density. Shared by the launcher
// (src/main.cpp) and the offline tests.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include "carrier.h"
namespace d2res {
constexpr int kNativeW=2016,kNativeH=2240;
struct Target {double linear=1;int eyeW=kNativeW,eyeH=kNativeH;double upscale=1;};
// VRChat keeps its full-size texture and draws the lowered picture into its corner (src/picture.h), so the fork's
// minimum eye size does not apply to the picture. Both sides are even (odd widths decode too; even is the lever's choice).
constexpr double kRatio[8]={1.17,1.25,1.5,1.75,2.0,2.5,3.0,3.5};
inline Target targetNative(int scale,int nativeW=kNativeW,int nativeH=kNativeH){
 scale=std::clamp(scale,0,7);Target t;t.linear=std::clamp(1./kRatio[scale],.25,1.);
 const int capW=std::max(256,(nativeW/2)*2),capH=std::max(64,(nativeH/2)*2);
 t.eyeW=std::clamp(int(std::ceil(nativeW*t.linear/2))*2,256,capW);
 t.eyeH=std::clamp(int(std::ceil(nativeH*t.linear/2))*2,64,capH);
 d2::Geometry g{};
 while(!d2::geometry(t.eyeW,t.eyeH,g)&&(t.eyeW<capW||t.eyeH<capH)){
  if(t.eyeW<capW)t.eyeW=std::min(capW,t.eyeW+2);
  if(t.eyeH<capH)t.eyeH=std::min(capH,t.eyeH+2);
 }
 t.upscale=std::clamp(std::round(100.*nativeW/t.eyeW)/100.,1.,3.);return t;
}
// SteamVR resolution settings are pixel-count multipliers: the eye's linear size follows sqrt.
inline double pixelFraction(double linear){return linear*linear;}
// The closed loop never goes below 85% of its open-loop step (launcher_fps.h). When the target changes while the
// resolution is already lowered (the slider moves to a smaller picture), the open-loop
// step of the old target would hold the eye above the new one, the bridge would never find the picture, and the loop
// waits for it: a smaller target lowers the floor to what the observed eye needs.
inline double retargetOpen(double openFraction,double fraction,int observedW,int observedH,const Target& t){
 if(observedW<=0||observedH<=0)return openFraction;
 double need=std::max(double(t.eyeW)/observedW,double(t.eyeH)/observedH);
 return std::min(openFraction,std::clamp(fraction*need*need,.05,1.));
}
// Closed loop on the eye VRChat actually renders: the next pixel fraction (relative to the user's
// own setting) that brings the observed eye (w x h at `fraction`) to the target. Unity and SteamVR
// round, so a result within 1% is left alone.
inline double nextFraction(double fraction,int observedW,int observedH,const Target& t){
 if(observedW<=0||observedH<=0)return fraction;
 double need=std::max(double(t.eyeW)/observedW,double(t.eyeH)/observedH);
 double next=std::clamp(fraction*need*need,.05,1.);
 return std::abs(next/fraction-1)<.01?fraction:next;
}
// The lever's decisions (launcher_fps.h executes them through SteamVR), kept here without SteamVR so that
// tests/lever_picture_test.cpp can run them. One step per 500 ms launcher tick.
//
// Native-eye headset session 1 (updates/native-eye/headset-session-1-report.md): a correction step took the
// eye from 1008 to about 929 px wide, the bridge never found that picture, and the loop only waited: three
// dead minutes at the lowered resolution. Rules since then:
//  - Unverified for kUnverifiedMs after a step has settled (the search's three windows take about 10 s): go back to the last fraction whose picture was verified, once;
//    with no such fraction, Nudge once: one pixel wider (the uploaded avatar writes nothing at an odd eye width,
//    and one pixel changes the parity); unverified again: Release, which gives the user's resolution back and latches.
//  - Latched means no lowering until the user changes something (scale, native eye, mode, the option) or the
//    benchmark changes phase: without the latch the next tick would lower again, and every step hitches VRChat.
//    A released lever tries again by itself only after the picture has been verified at the user's resolution
//    for kRetryMs, and only kMaxRetries times in a row without a lowering that worked (a menu that hid the avatar's data for a while must not cost the
//    saving for the rest of the session).
//  - At most kMaxCorrections correction steps per lowering, and none after a fallback.
//  - expectedW/H: the eye this fraction should give (the bridge's search hint). The old hint was the target,
//    which is wrong after a correction or under the 85% floor.
//  - Armed (headset session 2, native-eye-2): VRChat's first eye texture appeared while the avatar had not loaded
//    (loading screen), and the lever lowered 0.1 s later with nothing verified. Never Lower until the bridge has
//    verified the full-size picture continuously for kArmMs (WaitCarrier until then). A Release that is not followed by a
//    verified full-size picture within kConfirmMs does not latch (there is no carrier at all, so the lowered size is not
//    to blame): back to WaitCarrier. Three such releases in a row latch anyway (kMaxUnconfirmed).
// Block 3 (headset 2026-11-21): SteamVR's supersample scale has a floor of 0.2 (launcher_fps.h apply() clamps to it, as
// SteamVR's own slider does). At 2.5x and 3x the lever asked for 0.161 and 0.112 of the pixels; VRChat drew the 0.2 picture
// (900x1000, decoded from the session's raw capture), the bridge searched 16 px around 673x748, and the lever cycled
// lower, wait, nudge, release for the whole session. The launcher now passes the floor as minFraction (relative to the
// user's own scale), so the lever asks for what SteamVR will give and hints at that picture: those scales lock at the
// floor, about 2.24x, as 2x does.
constexpr double kSteamVrMinScale=.2;
constexpr uint64_t kSettleMs=3000,kUnverifiedMs=10000,kRetryMs=20000,kArmMs=3000,kConfirmMs=8000,kNoStreamMs=60000;constexpr int kMaxCorrections=2,kMaxRetries=2,kMaxUnconfirmed=3;
struct Lever {
 enum Act {None,WaitSize,NotNeeded,Lower,Settling,Waiting,Correct,Fallback,Release,Latched,Restore,Steady,Nudge,WaitCarrier};
 double minFraction=.05; // the smallest fraction SteamVR will apply (kSteamVrMinScale over the user's scale; set by the launcher)
 bool lowered=false,latched=false;double fraction=1,openFraction=1,goodFraction=0;int corrections=0,nativeW=0,nativeH=0,targetW=0,targetH=0;
 uint64_t changedAt=0,unverifiedSince=0,fullSince=0,verifiedSince=0,noStreamSince=0;int retries=0,unconfirmed=0;bool nudged=false,confirmed=true;
 static const wchar_t* name(Act a){static const wchar_t* const n[]={L"none",L"wait-size",L"not-needed",L"lower",L"settling",L"waiting",L"correct",L"fallback",L"release",L"latched",L"restore",L"steady",L"nudge",L"wait-carrier"};return n[a];}
 // True for the acts that change SteamVR's resolution.
 static bool changes(Act a){return a==Lower||a==Correct||a==Fallback||a==Release||a==Restore||a==Nudge;}
 int expectedW()const{return lowered&&nativeW>0?int(std::floor(nativeW*std::sqrt(fraction)+1e-6)):0;}
 int expectedH()const{return lowered&&nativeH>0?int(std::floor(nativeH*std::sqrt(fraction)+1e-6)):0;}
 void unlatch(){latched=false;retries=0;fullSince=0;confirmed=true;unconfirmed=0;}
 void forget(){lowered=false;fraction=1;goodFraction=0;corrections=0;unverifiedSince=0;noStreamSince=0;nudged=false;}
 // want: lower now. observed: VRChat's picture as the bridge sees it, from a live stream; verified: the bridge
 // decodes advancing frames at that size.
 Act step(uint64_t now,bool want,const Target& t,int obsW,int obsH,bool verified){
  if(!want){latched=false;retries=0;fullSince=0;verifiedSince=0;confirmed=true;unconfirmed=0;if(lowered){forget();changedAt=now;return Restore;}return None;}
  if(!lowered){if(verified&&obsW>0&&obsH>0){if(!verifiedSince)verifiedSince=now;}else verifiedSince=0;}
  if(latched&&!confirmed){
   // Released, and not yet seen at full size: only a verified full-size picture makes the release a real latch.
   if(verified&&obsW>0&&obsH>0){confirmed=true;unconfirmed=0;}
   else if(now-changedAt>=kConfirmMs){
    if(++unconfirmed>=kMaxUnconfirmed){confirmed=true;return Latched;}
    latched=false;fullSince=0;verifiedSince=0;return WaitCarrier;
   }else return Latched;
  }
  if(latched){
   if(!verified||obsW<=0||obsH<=0){fullSince=0;return Latched;}
   if(!fullSince)fullSince=now;
   if(retries>=kMaxRetries||now-fullSince<kRetryMs)return Latched;
   latched=false;retries++;fullSince=0;
  }
  if(!lowered){
   if(obsW<=0||obsH<=0)return WaitSize;
   double need=std::max(double(t.eyeW)/obsW,double(t.eyeH)/obsH);if(need>=.99)return NotNeeded;
   if(!verified||now-verifiedSince<kArmMs)return WaitCarrier;
   nativeW=obsW;nativeH=obsH;lowered=true;fraction=openFraction=std::clamp(need*need,std::max(.05,minFraction),1.);goodFraction=0;corrections=0;nudged=false;targetW=t.eyeW;targetH=t.eyeH;changedAt=now;unverifiedSince=0;return Lower;
  }
  if(t.eyeW!=targetW||t.eyeH!=targetH){targetW=t.eyeW;targetH=t.eyeH;corrections=0;
   // Block 3 (headset 2026-11-21, 03:46:38): the slider moved from 2.5x to 2x half a second after a lowering. The old rule only
   // lowered the open-loop floor, so the lever kept waiting at the 2.5x fraction (unfindable then), nudged, released, and
   // lowered to 2x on its 20 s retry: about 50 s from the slider to DLSS. A new target now gets its own open-loop step at
   // once, from the native eye measured at the lowering; the picture verified before stays the fallback.
   if(nativeW>0&&nativeH>0){const double need=std::max(double(t.eyeW)/nativeW,double(t.eyeH)/nativeH);const double next=std::clamp(need*need,std::max(.05,minFraction),1.);
    if(std::abs(next/fraction-1)>=.01){if(verified&&obsW>0&&obsH>0)goodFraction=fraction;fraction=openFraction=next;nudged=false;changedAt=now;unverifiedSince=0;return Correct;}}
   openFraction=std::max(retargetOpen(openFraction,fraction,obsW,obsH,t),minFraction);}
  if(now-changedAt<kSettleMs)return Settling;
  // (dlssflow4-4, headset 2026-12-03 12:09:54: a world load stopped the bridge's stream (observed 0x0) for 5 s; the 10 s
  // unverified clock ran through it, released, and the 20 s latch plus re-arm kept DLSS off for about 55 s. No live
  // stream says nothing about the lowered size, so the clock waits for one, for at most kNoStreamMs.)
  if(obsW<=0||obsH<=0){if(!noStreamSince)noStreamSince=now;if(now-noStreamSince<kNoStreamMs){unverifiedSince=0;return Waiting;}}else noStreamSince=0;
  if(!verified||obsW<=0||obsH<=0){
   if(!unverifiedSince)unverifiedSince=now;
   if(now-unverifiedSince<kUnverifiedMs)return Waiting;
   if(goodFraction>0&&goodFraction!=fraction){fraction=goodFraction;goodFraction=0;corrections=kMaxCorrections;changedAt=now;unverifiedSince=0;return Fallback;}
   if(!nudged&&goodFraction==0&&nativeW>0&&expectedW()>0){nudged=true;double w=double(expectedW()+1)/nativeW;fraction=std::clamp(w*w+1e-7,std::max(.05,minFraction),1.);corrections=kMaxCorrections;changedAt=now;unverifiedSince=0;return Nudge;}
   forget();latched=true;confirmed=false;verifiedSince=0;changedAt=now;return Release;
  }
  unverifiedSince=0;
  // Unity and SteamVR round: a small correction only, never far below the open-loop step.
  double next=std::max({nextFraction(fraction,obsW,obsH,t),openFraction*.85,minFraction});if(std::abs(next/fraction-1)<.01)next=fraction;
  if(next!=fraction&&corrections<kMaxCorrections){goodFraction=fraction;corrections++;fraction=next;changedAt=now;unverifiedSince=0;return Correct;}
  goodFraction=fraction;retries=0;return Steady;
 }
};
}
