#pragma once
// Record button (launcher "Record"; control.ini record=1, recordHeight): the bridge's state for the jitter-free video
// picture. The operations are in d2_record_ops.h (they need the Host, the Slot and dispatch).
//
// What is recorded: the left eye's DLSS picture as the warp makes it for the compositor, but with the RENDER frame's
// pose jitter removed instead of the display tick's. The proxy the compositor samples carries U_d = K J_d^-1 K^-1
// (src/unjitter.h) so that the compositor's reprojection cancels the display jitter; read raw it moves by J_r J_d^-1
// at every tick. The record warp uses U_r = K J_r^-1 K^-1, J_r the jitter of the pose VRChat rendered the frame with:
// the picture a camera at the true head pose sees, which only changes when VRChat delivers a new frame.
//
// J_r: the driver's slot at VRChat's pose read is not reported. The candidates are the last few display slots before
// the frame was accepted; the one whose de-jittered camera rotation continues the previous frames' rotation best
// (constant angular velocity) is taken. The jitter (about 0.07 degrees) is far larger than the error of that
// prediction at 80 Hz.
#include <deque>
#include "record_shared.h"
namespace d2rec {
struct State {
 bool on=false;int height=1080;
 HANDLE map=nullptr;D2RShared* shared=nullptr;double openTried=-1e9;
 // The warp's output at about twice the video size (box-shrunk into `video`), and the read-back ring.
 ComPtr<ID3D11Texture2D> big,video;ComPtr<ID3D11ShaderResourceView> bigView;ComPtr<ID3D11UnorderedAccessView> bigUav,videoUav;
 UINT bigW=0,bigH=0,w=0,h=0,proxyW=0,proxyH=0;
 ComPtr<ID3D11ComputeShader> shrink;ComPtr<ID3D11Buffer> constants;
 struct Stage{ComPtr<ID3D11Texture2D> texture;ComPtr<ID3D11Query> done;bool pending=false;double qpc=0;UINT w=0,h=0;};
 Stage stage[3];
 bool drawn=false,flip=false;uint64_t lastTick=0,seq=0,copiedSeq=~0ull;int copiesLeft=0;double copiedAt=0;
 uint64_t frames=0,drops=0;
 // The accepted left-eye frame's render jitter (pattern pixels and their angles); haveJitter false: no jitter driven.
 bool haveJitter=false;double px=0,py=0;D2JAngles angles{};int lastOffset=1;
 struct Past{d2::M3 rotation;double time;};std::deque<Past> past;
 ~State(){d2rClose(map,shared);}
};
}
