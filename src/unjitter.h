#pragma once
// Pose-jitter phase B (updates/pose-jitter-b/README.md): removing the driver's jitter from the
// displayed picture, inside the compositor.
//
// The jitter driver rotates every HMD pose by J(slot) in head axes. VRChat renders frame r with the
// pose q_r J_r, and the compositor knows that. At a display tick d the compositor reads the pose
// q_d J_d and reprojects the frame by the difference of the two, so the picture lands as if the
// head were at q_d J_d. The head is at q_d: the world appears rotated by J_d, a different J at
// every tick (shimmer of about one display pixel).
//
// The bridge writes the picture the compositor samples, so it can cancel that. For the compositor's
// reprojection to land right, the picture must be what a camera at
//     stamped camera * J_d^-1        (cameraToWorld, J_d in the camera's own axes)
// sees: then stamped^-1-relative reprojection adds J_d back and the two cancel (first order; the
// cross term with the head's motion between render and display is below 0.001 px). So every output
// pixel p samples the stamped camera's picture at
//     U p,   U = K J_d^-1 K^-1,
// K the eye's pixel camera. U is a pre-transform of the output pixel in d2_warp.hlsl: everything
// after it (DLSS output, fill, UI, fallback) is addressed in the stamped camera, as before.
//
// J is given in head axes; an eye camera can be rotated against the head (the Index cants each
// display outward). The rotation between the two eyes' stamped views of one frame gives each eye's
// half of it, with no OpenVR query (cant below).
#include "carrier.h"
#include "jitter_core.h"
#include "jitter_shared.h"
namespace d2u {
inline d2::M3 matrix(const d2j::Quat& q){
 d2::M3 m{{1-2*(q.y*q.y+q.z*q.z),2*(q.x*q.y-q.z*q.w),2*(q.x*q.z+q.y*q.w),
           2*(q.x*q.y+q.z*q.w),1-2*(q.x*q.x+q.z*q.z),2*(q.y*q.z-q.x*q.w),
           2*(q.x*q.z-q.y*q.w),2*(q.y*q.z+q.x*q.w),1-2*(q.x*q.x+q.y*q.y)}};return m;
}
inline d2::M3 transpose(const d2::M3& m){d2::M3 o;for(int r=0;r<3;r++)for(int c=0;c<3;c++)o.at(r,c)=m.at(c,r);return o;}
inline d2::M3 identity(){return d2::M3{{1,0,0,0,1,0,0,0,1}};}
// Camera-from-head rotation of each eye. The stamped views are Unity worldToCamera matrices (camera
// axes x right, y up, z back, as OpenVR's head axes; the world's handedness cancels between the two
// eyes). left * right^-1 takes right-camera vectors to left-camera vectors; the head lies halfway.
struct Cant {bool valid=false;d2::M3 eye[2]{identity(),identity()};double degrees=0;};
inline Cant cant(const d2::Packet& left,const d2::Packet& right){
 Cant c;d2::M3 lr=d2::multiply(d2::rotation(left),transpose(d2::rotation(right)));
 double m[3][3];for(int r=0;r<3;r++)for(int k=0;k<3;k++)m[r][k]=lr.at(r,k);
 double v[3];d2j::rotationVector(d2j::fromMatrix(m),v);double angle=std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
 if(!(angle<.6))return c; // not a headset's two eyes
 c.eye[0]=matrix(d2j::fromRotationVector(v[0]*.5,v[1]*.5,v[2]*.5));c.eye[1]=matrix(d2j::fromRotationVector(-v[0]*.5,-v[1]*.5,-v[2]*.5));
 c.valid=true;c.degrees=angle*.5*180/3.14159265358979323846;return c;
}
// J (pattern offset px, py in pattern pixels of pixelRad) as a rotation in the eye camera's axes.
inline d2::M3 cameraJitter(const d2::M3& cameraFromHead,double px,double py,double pixelRad,double pixelRadY=0){
 return d2::multiply(d2::multiply(cameraFromHead,matrix(d2j::fromRotationVector(py*(pixelRadY>0?pixelRadY:pixelRad),px*pixelRad,0))),transpose(cameraFromHead));
}
// U: output pixel of the picture to show -> pixel of the stamped eye camera, both on the eye's
// outW x outH grid in the carrier's logical orientation (as d2::mapping's destination side).
inline d2::M3 homography(const d2::Packet& eye,int outW,int outH,const d2::M3& cameraFromHead,double px,double py,double pixelRad,double pixelRadY=0){
 d2::M3 k=d2::pixelCamera(eye,outW,outH,0,false);
 d2::M3 u=d2::multiply(d2::multiply(k,transpose(cameraJitter(cameraFromHead,px,py,pixelRad,pixelRadY))),d2::inverse(k));
 if(std::abs(u.a[8])<1e-9)throw std::runtime_error("Degenerate un-jitter");for(auto& v:u.a)v/=u.a[8];u.a[8]=1;return u;
}
// The same for an eye texture stored upside down (rows counted from the bottom).
inline d2::M3 flipRows(const d2::M3& u,int outH){d2::M3 f{{1,0,0,0,-1,double(outH),0,0,1}};return d2::multiply(d2::multiply(f,u),f);}
// The stamped view with a known jitter removed: what the eye camera's view matrix would be without
// the driver (view' = Jc view). Tests and the later phases (the true pose of a rendered frame).
inline d2::Packet withoutJitter(const d2::Packet& eye,const d2::M3& cameraFromHead,double px,double py,double pixelRad,double pixelRadY=0){
 d2::Packet o=eye;d2::M3 j=cameraJitter(cameraFromHead,px,py,pixelRad,pixelRadY);
 for(int r=0;r<3;r++)for(int c=0;c<4;c++){double v=0;for(int k=0;k<3;k++)v+=j.at(r,k)*eye.view[k*4+c];o.view[r*4+c]=float(v);}
 return o;
}

// The bridge's side of the shared memory: stamps compositor ticks, renews the driver's permission
// to jitter, and reads the jitter of the tick being drawn.
struct Link {
 HANDLE map=nullptr;D2JShared* shared=nullptr;double triedAt=-1e9,lastCall=0,tick=0;uint64_t ticks=0;bool allowed=true;int lastEye=-1;
 ~Link(){d2jClose(map,shared);}
 // Eye draws of one tick follow each other within about 2 ms (phase A traces); 3 ms starts a new tick (up to 9 ms if eye 0 -> eye 1).
 void call(double now,int eye=-1){
  if(!allowed)return;
  if(!shared&&now-triedAt>1){triedAt=now;shared=d2jOpen(map);}
  if(lastCall==0||(eye>=0&&eye==lastEye&&now-tick>.004)||now-lastCall>.009||(now-lastCall>.003&&!(lastEye==0&&eye==1))){
   tick=now;ticks++;if(shared){shared->bridge.ticks=ticks;shared->bridge.pid=int32_t(GetCurrentProcessId());shared->bridge.tickQpc=now;}
  }
  lastCall=now;
  lastEye=eye;
 }
 void ready(double now){if(shared)shared->bridge.readyUntilQpc=now+.25;}
 void picture(int eye,const d2::Packet& packet,double now){
  if(!shared||eye<0||eye>1)return;
  const double w=d2::number(packet.words[48]),h=d2::number(packet.words[49]);
  const D2JAngles angles{2/(packet.projection[0]*w),2/(std::abs(packet.projection[5])*h)};
  if(angles.valid())d2jWritePicture(shared,eye,angles,now);
 }
 void clearPictures(){
  if(shared)for(int eye=0;eye<2;++eye)d2jWritePicture(shared,eye,{},0);
 }
 double displayPeriodMs()const{if(!shared)return 0;D2JDriverBlock d;if(!d2jReadDriver(shared,d)||!(d.displayPeriod>0))return 0;return d.displayPeriod*1000.;}
 // The driver's jitter pattern (jitter_core.h), -1 without a driver block (record button, d2_record_ops.h).
 int pattern()const{if(!shared)return -1;D2JDriverBlock d;if(!d2jReadDriver(shared,d))return -1;return d.pattern;}
 void report(bool active,int64_t slot){if(shared){shared->bridge.unjitterActive=active?1:0;if(active)shared->bridge.unjitterSlot=slot;}}
 // The jitter in the display pose of this tick. The compositor reads its poses shortly before its
 // first eye draw, and the driver keeps slot boundaries away from both (jitter_driver.cpp), so the
 // slot half a millisecond before the tick stamp is the one the pose was read in.
 bool jitter(int slotOffset,double& px,double& py,D2JAngles& angles,int64_t& slot)const{
  if(!shared)return false;D2JDriverBlock d;if(!d2jReadDriver(shared,d))return false;
  if(shared->test.forceOn){
   slot=shared->test.forceSlot+slotOffset;
   angles={d.pixelRad,d.pixelRadY>0?d.pixelRadY:d.pixelRad};
  }
  else{
   if(!d.pid||!d.enabled||tick-d.beatQpc>2)return false; // no driver, or jitter off
   if(!d2jReadApplied(shared,angles))return false; // use the amplitudes the pose hook actually applied
   d2j::Schedule s;s.epoch=d.epoch;s.period=d.period;s.base=d.base;if(!(s.period>1e-3))return false;
   slot=d2j::slotAt(s,tick-.0005)+slotOffset;
  }
  d2j::patternOffset(d.pattern,slot,px,py);return angles.valid();
 }
};
}
