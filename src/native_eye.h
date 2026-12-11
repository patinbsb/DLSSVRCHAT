#pragma once
// Native eye (PROTOCOL.md): the DLSS input is VRChat's own eye render, drawn by a camera whose pose carries the
// SteamVR driver's rotation jitter. This builds the "source camera" the rest of the bridge expects from it.
//
// The source camera is the stamped eye as it is: the driver's rotation jitter stays in the camera, reaches NGX as
// camera motion, and the motion vectors (from consecutive stamped views) carry it exactly. The bridge does not need
// the jitter's slot. (A slot finder that removed the rotation and handed it to NGX as a projection jitter measured
// 1-5 dB worse at the periphery: NGX takes one uniform jitter and the rotation's residual grows towards the edge.)
//
// The rest of the bridge describes the source as a render texture with 128 extra rows on top (the virtual packet
// strip), so the source packet describes a virtual camera of height EH + 128 whose lower EH rows are the picture.
// The principal point's sub-pixel part is a constant DLSS jitter offset (d2::jitter).
#include "unjitter.h"
namespace d2n {
constexpr int kStrip=128;
inline uint32_t bitsOf(float v){uint32_t u;memcpy(&u,&v,4);return u;}
struct Source {
 d2::Words words{};
 double jitterX=0,jitterY=0; // d2::jitter(S): the sub-pixel part handed to DLSS (before the NGX sign rule)
};
// avatar: the derived source packet words (kind 2, depth flag in word 59; d2_decode.hlsl finalize). eye: the verified
// eye packet (the stamped, jittered camera). ew, eh: the eye picture.
inline Source source(const d2::Words& avatar,const d2::Packet& eye,int ew,int eh){
 Source out;out.words=avatar;
 const double flip=eye.flip,xp=ew*.5*(1-eye.projection[2]),yp=eh*.5*(1+flip*eye.projection[6]);
 const int rtH=eh+kStrip;
 float view[16],projection[16];
 for(int n=0;n<16;n++){view[n]=eye.view[n];projection[n]=eye.projection[n];}
 projection[5]=float(eye.projection[5]*double(eh)/rtH);
 projection[2]=float(1-2*xp/ew);
 projection[6]=float(flip*(2*(yp+kStrip)/rtH-1));
 for(int n=0;n<16;n++){out.words[8+n]=bitsOf(view[n]);out.words[24+n]=bitsOf(projection[n]);}
 out.words[48]=bitsOf(float(ew));out.words[49]=bitsOf(float(rtH));out.words[50]=bitsOf(float(1+1./ew));out.words[51]=bitsOf(float(1+1./rtH));
 out.words[53]=eye.words[53];out.words[63]=d2::hash(out.words);
 d2::Packet p=d2::packet(out.words);auto j=d2::jitter(p,ew,rtH);out.jitterX=j[0];out.jitterY=j[1];
 return out;
}
}
