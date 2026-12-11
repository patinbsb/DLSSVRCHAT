#pragma once
#include <windows.h>
#include <stdint.h>
#include <cstring>
#ifndef VU_MOTION_TRACE_NAME
#define VU_MOTION_TRACE_NAME L"Local\\vrupscale.motion-trace.v1"
#endif
constexpr uint32_t kMotionTraceMagic=0x31544d56, kMotionTraceRing=4096;
#pragma pack(push,8)
struct MotionTraceEntry {
 volatile LONG serial;
 int32_t stream, slice, side;
 uint32_t width,height;
 double drawSec,readbackSec;
 float model[8]; // centre x=model[0], y=model[3], fit weight=model[6]; input pixels
};
struct MotionTraceShared {
 uint32_t magic,size;
 volatile LONG total,enabled,tick;
 uint32_t reserved;
 MotionTraceEntry entries[kMotionTraceRing];
};
#pragma pack(pop)
static_assert(sizeof(MotionTraceEntry)==72,"trace ABI");
static_assert(sizeof(MotionTraceShared)==24+72*kMotionTraceRing,"trace ABI");
// Single producer under compositor work lock. Diagnostic reader is read-only except heartbeat.
inline void MotionTracePublish(MotionTraceShared* s,int stream,int slice,int side,
 unsigned w,unsigned h,double draw,double readback,const float* model) {
 if(!s || s->magic!=kMotionTraceMagic || s->size!=sizeof(*s) || !s->enabled ||
    GetTickCount()-DWORD(s->tick)>2000) return;
 const uint32_t serial=uint32_t(s->total)+1;
 auto& e=s->entries[(serial-1)%kMotionTraceRing];
 InterlockedExchange(&e.serial,0);
 e.stream=stream;e.slice=slice;e.side=side;e.width=w;e.height=h;
 e.drawSec=draw;e.readbackSec=readback;std::memcpy(e.model,model,sizeof(e.model));
 MemoryBarrier();InterlockedExchange(&e.serial,LONG(serial));InterlockedExchange(&s->total,LONG(serial));
}
