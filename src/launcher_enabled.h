#pragma once
// The launcher's rule for the avatar's DLSSFLOW3Enabled (OSC), as a pure state machine (tests/launcher_enabled_test.cpp).
// The launcher owns the parameter:
//  - it sends it when the mode changes (the caller sends and calls sent());
//  - when VRChat starts, it sends the current mode (on in DLSS, off in Original);
//  - while the carrier is wanted (DLSS mode, not a benchmark's native phase, not a suite step that turns it off), it sends
//    "on" again once the bridge has reported no verified picture for kMissingMs, at most every kMissingMs.
// A session whose carrier is present gets no resends, so the radial toggle works until the carrier is missing. The bridge
// drops pictureVerified 250 ms after its last decoded frame (src/picture.h kFailMs) and writes status.json every 500 ms,
// so a missing carrier is resent about 2 to 3 s after it went.
#include <cstdint>
namespace d3enabled {
constexpr uint64_t kMissingMs=2000;
constexpr uint64_t kOffStartupWindowMs=30000,kOffStartupRetryMs=3000,kOffSteadyRetryMs=15000;
enum class Send{None,Off,On};
struct Rule {
 uint64_t missingSince=0,sentAt=0,startedAt=0;bool vrchatWas=false;
 // The caller sent a value now (mode change, benchmark phase, suite step).
 void sent(uint64_t now){sentAt=now;missingSince=0;}
 // One launcher update (500 ms). dlss: the mode is DLSS; wanted: the carrier is wanted now; verified: a stream reports a
 // verified picture in a status.json younger than 4 s.
 Send tick(uint64_t now,bool vrchat,bool dlss,bool wanted,bool verified){
  Send out=Send::None;
  if(vrchat&&!vrchatWas){startedAt=now;out=dlss?Send::On:Send::Off;sent(now);}
  vrchatWas=vrchat;
  if(out!=Send::None)return out;
  if(!vrchat){missingSince=0;startedAt=0;return Send::None;}
  if(!wanted){
   missingSince=0;
   if(!dlss){
    const uint64_t interval=(startedAt&&now>=startedAt&&now-startedAt<=kOffStartupWindowMs)?kOffStartupRetryMs:kOffSteadyRetryMs;
    if(now-sentAt>=interval){sentAt=now;return Send::Off;}
   }
   return Send::None;
  }
  if(verified){missingSince=0;return Send::None;}
  if(!missingSince)missingSince=now;
  if(now-missingSince>=kMissingMs&&now-sentAt>=kMissingMs){sentAt=now;missingSince=now;return Send::On;}
  return Send::None;
 }
};
}
