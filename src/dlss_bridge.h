// C ABI between the vrupscale fork's hook layer (MinGW, vrupscale_dlss/src/dlss.cpp) and
// dlss_bridge.dll (MSVC, src/dlss_bridge.cpp). Plain data only: both compilers lay it out alike on x64.
#pragma once
#include <stdint.h>
#include <stddef.h>

struct ID3D11Device;
struct ID3D11ShaderResourceView;
struct ID3D11UnorderedAccessView;

// One DLSS evaluation of one eye (one slice of one vrupscale stream), on the device's immediate
// context, from inside a hooked draw.
struct VbDlssDesc {
    uint32_t size;                       // sizeof(VbDlssDesc)
    ID3D11Device *device;
    uint64_t key;                        // one DLSS history per key (stream id and slice)
    ID3D11ShaderResourceView *source;    // the eye texture, Texture2DArray view of all slices
    ID3D11ShaderResourceView *flow;      // vrupscale's Flow2 (L2 grid, float4), Texture2DArray view
    ID3D11ShaderResourceView *ctrl;      // vrupscale's Ctrl (raw buffer: word 1 = new frame)
    ID3D11UnorderedAccessView *proxy;    // the compositor-visible proxy, Texture2DArray UAV
    uint32_t srcX, srcY, srcW, srcH;     // content rectangle in the source (DLSS input size)
    uint32_t outX, outY, outW, outH;     // where it goes in the proxy (DLSS output size)
    uint32_t srcSlice, flowSlice, proxySlice;
    uint32_t flowW, flowH;               // L2 grid size
    uint32_t xform;                      // 0 raw (display-encoded), 1 linear from an sRGB view
    uint32_t reset;                      // history must start over
    uint32_t force;                      // 1: write the proxy even if the frame is not new (repaint);
                                         // 2: a new frame that DECIDE saw at an earlier draw;
                                         // 3: hold: no evaluation, a new frame gets the latest output
    uint32_t quality;                    // 0 = by ratio, else NVSDK_NGX_PerfQuality_Value + 1
    uint32_t timed;                      // may take GPU timestamps (sampled)
    float biasStrength;                  // 0..1: (1 - flow confidence) * this -> bias-current-colour mask
    float depth;                         // constant depth value (no real depth exists)
    float maxGapMs;                      // a longer gap between evaluations resets the history
    uint32_t preset;                     // 0 = NGX's default, else NVSDK_NGX_DLSS_Hint_Render_Preset_* (J = 10, K = 11, ...)
    uint32_t motion;                     // 0: vrupscale's flow; 1: head rotation (homography) where the flow follows its
                                         // global model, the flow where it does not (independent motion); 2: the same,
                                         // the GPU picking the frame's rotation (below)
    float homography[9];                 // motion 1: current input pixel (centre, homogeneous) -> previous, row-major
    // motion 2: the image picks the pose. poseRot holds the eye-to-tracking rotations of game frames
    // poseBase + i (bit i of poseMask: known). A one-thread pass on the GPU compares each candidate's
    // rotation from the history's last chosen frame (kept on the GPU) with this frame's measured global
    // motion (vrupscale's GLOBAL model, current -> previous) and takes the closest; the flow where none
    // fits within 0.15 px + 0.3 x the measured shift (at most poseMaxErr px) or the fit has too little structure.
    ID3D11ShaderResourceView *model;     // vrupscale's Model (raw buffer, 64 B per slice: a0..a5, weight, inliers)
    uint32_t modelSlice;
    uint32_t poseBase, poseMask;         // candidate frame indices, which are known
    uint32_t poseExpect;                 // the frame the time match gives (the tie-break with no history yet)
    float poseRot[8][9];                 // row-major 3x3 per candidate
    float poseProj[4];                   // tangents left, right, top, bottom (y down)
    float poseMaxErr;
    float jitter[2];                     // measured source-camera jitter in input pixels
    float sharpen;                       // 0 off, else RCAS strength 0..1 on the DLSS output
};

// motion 4 (DLSSFLOW3 v7, inside dlssflow3_bridge.dll only, so VbDlssDesc and the fork's ABI stay
// unchanged): full camera motion with depth. desc.homography holds G; a pixel p with linear eye
// depth z (metres) was at q = z * G * p + translation (homogeneous, input px); with no valid depth
// (0) it was at G * p. depthSource is sampled at p / depthStep. DLSS receives device depth
// depthNear / z with the DepthInverted flag (0 = far).
struct VbDepthMotion {
    ID3D11ShaderResourceView *depthSource;   // Texture2DArray<float> linear eye depth, 0 invalid
    uint32_t depthStep, depthW, depthH;
    float translation[3];
    float depthNear;
    // v11 object motion (d2_flow.hlsl): residual vectors (input px, float2) per residualStep x
    // residualStep block, added to the camera motion; null = camera motion only.
    ID3D11ShaderResourceView *residual;
    uint32_t residualStep;
    bool fillInvalidDepth = false;
    bool autoExposure = true;
    bool floatOutput = false;
    float motionBias = 0, motionBiasThreshold = .04f, motionBiasRamp = .04f;
    ID3D11ShaderResourceView *depthScale = nullptr;
    uint32_t depthScaleStep = 0;
    bool depthScaleSmooth = false;
    bool depthScaleGate = false;
    float motionReject = .25f; // 0.25 = depth-only foreground bias (zero static sparkle)
    float movingSharpen = 0;
    bool residualGate = false;
    bool residualFlipY = false;
    bool residualHybrid = false;
    ID3D11ShaderResourceView* parts = nullptr;
    bool avatarVote = false;
    const wchar_t* motionDump = nullptr;
    bool residualReplace = false;
    float uiBias = 0;
    ID3D11ShaderResourceView* uiMask = nullptr;
    unsigned uiRect[4] = {};
    int ownBodyMotion = 1;   // 1 = head rotation only for D4N1 class 1 own-body pixels
    float foveate = .65f, foveaMargin = .02f, foveaBand = .05f, foveaJitter[2] = {-1.f, -1.f};
    bool mirrorReproj = true;
};

struct VbStats {
    int evals, created, resets, failures, slots, gpuSamples;
    double cpuMs, cpuMaxMs, createMs;    // CPU time on the render thread (sums, max)
    double gpuPrepareMs, gpuDlssMs, gpuStoreMs;   // sums over gpuSamples
    double initMs;                       // NGX initialization (render thread, once)
    int stateLeaks;                      // VB_CHECKSTATE=1: bindings that differed after an evaluation
    // motion 2 (read back from the GPU, a call or two late): chosen frame minus the time match's,
    // -3..+4; frames with the pose, with the flow (no candidate fits / too little structure / no
    // history or candidate); sum of the chosen candidates' fit error (px)
    int posePick[8], poseUsed, poseFlowErr, poseFlowWeak, poseFlowNone;
    double poseErrSum;
};

typedef int (*PFN_vb_start)(ID3D11Device *, const wchar_t *runtimes, const wchar_t *cache, char *msg, int size);
typedef int (*PFN_vb_status)(ID3D11Device *, char *msg, int size);   // initializes NGX the first time; 1 ready, -1 failed
typedef int (*PFN_vb_eval)(const VbDlssDesc *, char *msg, int size); // 0 evaluated (or held), 1 created+evaluated,
                                                                      // 2 nothing to hold yet, -1 failed
typedef void (*PFN_vb_release)(ID3D11Device *, uint64_t key);
typedef int (*PFN_vb_stats)(ID3D11Device *, VbStats *out, int reset);   // reset 2: also wait for the pose pick counters (self-test)

// Offline only (v11 tests): presentation counters of one stream (d2_present_stats).
struct D2PresentStats {
    uint32_t size;
    uint64_t presented, fallback, evaluations, depthPresented, filledPresented, overlayFrames, overlayPixels, flowFrames;
    int preset;
    uint32_t dlssW, dlssH;
    double tickGpuAvgMs, decoderGpuMs;
    // Weekend run (2026-11-14): new VRChat frames accepted, and of them those accepted on the draw that submitted their own
    // decode (same tick). A bridge built before these fields takes the shorter size (D2_PRESENT_STATS_V1_SIZE).
    uint64_t newFrames, sameDrawFrames;
};
#define D2_PRESENT_STATS_V1_SIZE (offsetof(D2PresentStats, newFrames))
typedef int (*PFN_d2_present_stats)(ID3D11Device *, uint64_t key, D2PresentStats *out);

