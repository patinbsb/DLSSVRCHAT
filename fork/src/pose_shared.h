// (fork) Shared-memory pose feed from the dashboard app (src/dlss_overlay.cpp, an OpenVR client) to
// the DLL inside vrcompositor.exe: the HMD pose the game rendered each of its frames with, from
// SteamVR's frame timings (Compositor_FrameTiming::m_HmdPose). Plain C layout, shared verbatim by
// both sides; bump kVuPoseLayout on any change.
//
// The app creates the mapping and writes; the DLL only reads. Each entry is a seqlock (odd while
// being written). An entry lives at slot frameIndex % kVuPoseRing and is written again while SteamVR
// still lists the frame (its pose and times can be filled in late).
#pragma once

#include <stdint.h>

#define VU_POSE_NAME L"Local\\vrupscale.pose.v1"

enum : uint32_t { kVuPoseMagic = 0x31535056u /* "VPS1" */, kVuPoseLayout = 2, kVuPoseRing = 512 };

#pragma pack(push, 4)

typedef struct VuPoseEntry {
    volatile int32_t seq;
    uint32_t frameIndex;          // the game's frame (Compositor_FrameTiming::m_nFrameIndex)
    double submitSec;             // when the game submitted it (second Submit), in SteamVR's clock (+ clockOffset:
                                  // QueryPerformanceCounter seconds); huge while only the early pose is in
    double vsyncSec;              // the vsync it was for (Compositor_FrameTiming::m_flSystemTimeInSeconds), same clock
                                  // (since layout 2); huge while only the early pose is in
    float pose[3][4];             // HmdMatrix34_t: head to tracking space
    int32_t valid;                // bPoseIsValid
    uint32_t presents;            // m_nNumFramePresents (so far)
} VuPoseEntry;

typedef struct VuPoseShared {
    uint32_t magic, layout, size, pid;
    volatile uint32_t tick;       // GetTickCount() of the app's last write
    float eyeProj[2][4];          // GetProjectionRaw per eye: tangents left, right, top, bottom (top < bottom, y down)
    float eyeToHead[2][3][4];     // GetEyeToHeadTransform per eye
    double clockOffset;           // added to SteamVR's frame time (seconds) to get QueryPerformanceCounter seconds
    VuPoseEntry e[kVuPoseRing];
} VuPoseShared;

#pragma pack(pop)
