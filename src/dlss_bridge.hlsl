// DLSS stage of the vrupscale fork (dlss_bridge.dll). Compute passes around one NGX evaluation:
//   choose   (motion 2 only, one thread) the image picks the pose: of the candidate game frames'
//            head rotations, the one whose motion from the history's last chosen frame best fits this
//            frame's measured global motion (vrupscale's GLOBAL model). Writes that homography and
//            the chosen frame to the history's PoseState; the next frame starts from it.
//   prepare  content rectangle of the eye texture -> DLSS colour input (display-encoded RGBA8),
//            vrupscale's L2-grid flow -> per-pixel motion (input px, current -> previous, the DLSS
//            convention), and 1 - flow confidence -> the bias-current-colour mask. With a pose
//            (Pose[0].w = 1, or 2 and PoseState says use it), the motion where the flow follows its
//            global model is the head rotation's instead: the homography from this pixel to where
//            it was (exact to well under a hundredth of a pixel; the global model's fit is not), the
//            flow elsewhere.
//   store    DLSS output -> the compositor-visible proxy, inside the content rectangle; with
//            Extra.x > 0, sharpened on the way (RCAS, AMD FSR 1's contrast-adaptive sharpening).
// The CPU cannot tell a new game frame from a re-sampled old one; vrupscale's FP/DECIDE pass knows
// (Ctrl word 1). For a frame that is not new, prepare leaves the colour input as it was (the last new
// frame) and writes zero motion, so the evaluation that follows sees an exact repeat; store writes
// the proxy only for a new frame or a forced repaint.

cbuffer Params : register(b0)
{
    uint4 SrcRect;    // x, y, w, h in the source texture (w, h = DLSS input size)
    uint4 OutRect;    // x, y, w, h in the proxy (w, h = DLSS output size)
    uint4 Slices;     // source slice, flow slice, proxy slice, xform (0 raw, 1 linear from an sRGB view)
    float4 FlowInfo;  // L2 grid width, height, bias strength, force (0 no, 1 repaint, 2 new frame)
    float4 Pose[3];   // homography rows (current input pixel -> previous); Pose[0].w = 1: use it, 2: PoseState's
    float4 Extra;     // x RCAS strength, y extend valid depth near invalid cells
    float4 Motion4;   // motion 4 (Pose[0].w = 4): translation g (input px, homogeneous), near plane
    uint4 DepthInfo;  // motion 4: depth step, depth width, height, depth present
    uint4 ResidualInfo;   // v11 motion 4: residual block size (0 none), blocks across, down; w 1: idea 30's depth gate
    float4 Detect;        // goal 2026-11-20 motion 4: motionBias strength (0 off), threshold, ramp (display-encoded 0..1),
                          // w movingSharpen: RCAS strength added where the same test fires (store pass)
    float4 Fovea;         // 2026-11-30 foveate: DLSS's output rectangle x, y, w, h (w 0: off)
    float4 FoveaInfo;     // margin, band (output px), the input's jitter to subtract (input px)
    float4 FoveaMore;     // x: the outer filter (0 Catmull-Rom, 1 FSR 1 EASU); y (prepare): own-body motion (0 camera, 1 rotation only, 2 none); z (prepare): bias under the UI mask (overlay 2); w (prepare): mirrorReject threshold
    uint4 UiRect;         // 2026-12-01 overlay 2: the UI mask's rectangle in the eye snapshot (x, y, flipped, eye height)
    uint4 NvofInfo;       // x: nvofGridW (0 off), y: nvofGridH, z: bit0 costBound, bit1 mirrorReproj, w: 0
};

cbuffer Pick : register(b1)
{
    float4 PickRot[24];   // 8 candidates' eye-to-tracking rotations, 3 rows each (xyz)
    float4 PickProj;      // tangents left, right, top, bottom (y down)
    uint4 PickInfo;       // first candidate's frame index, known-candidates mask, the time match's frame, model slice
    float4 PickGeo;       // input w, h, max error (px), force
};

SamplerState LinearClamp : register(s0);

float3 LinearToSrgb(float3 c)
{
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

// PoseState, per history (128 B): 0 valid, 4 frame index, 8 use the homography, 16 previous rotation
// (9 floats), 64 homography (9 floats). PickStats (host): 0 chosen - time match, -3..+4 (8 words),
// 32 pose used, 36 flow: no fit, 40 flow: weak model, 44 flow: no history or candidate, 48 error sum (1/1000 px)

Texture2DArray<float4>    Source : register(t0);
Texture2DArray<float4>    Flow2  : register(t1);   // dx, dy (input px), confidence, global flag
ByteAddressBuffer         Ctrl   : register(t2);   // vrupscale DECIDE: first, isNew, ...
ByteAddressBuffer         Model  : register(t3);   // vrupscale GLOBAL: per slice, 64 B: a0..a5, weight, inliers
RWTexture2D<unorm float4> Colour : register(u0);
RWTexture2D<float2>       Motion : register(u1);
RWTexture2D<unorm float>  Bias   : register(u2);
RWByteAddressBuffer       PoseState : register(u3);
RWByteAddressBuffer       PickStats : register(u4);
Texture2DArray<float>     SceneDepth : register(t4);  // motion 4: linear eye depth (metres), 0 invalid
RWTexture2D<float>        DepthOut  : register(u5);   // motion 4: DLSS device depth, near / z (0 far)
Texture2D<float2>         Residual  : register(t5);   // v11 motion 4: object motion beyond the camera's (d2_flow.hlsl)
Texture2D<float4>         PrevColour : register(t6);  // motionBias: the previous DLSS colour input (copied before this pass)
Texture2D<float>          DepthScale : register(t7);
Texture2DArray<float>     UiMask : register(t9);     // overlay 2: the decoder's overlay mask (eye snapshot coordinates)
Texture2D<float>          PrevDepth : register(t10); // depth disocclusion: previous DLSS device depth (near/z)
StructuredBuffer<uint>    Parts : register(t8);

// The hidden-area mask in the eye texture: black with alpha 0 (the carrier uses alpha, so only that pair is the mask).
// The mask is fixed in screen space, so the same test holds for the previous frame at any pixel.
bool MaskedAt(int2 p)
{
    const float4 n = Source.Load(int4(SrcRect.xy + clamp(p, int2(0, 0), int2(SrcRect.zw) - 1), Slices.x, 0));
    return n.a == 0 && all(n.rgb == 0);
}

// (own idea 41: the previous colour input is bound only when a pass reads it)
bool VoteBound() { uint w, h; PrevColour.GetDimensions(w, h); return w != 0; }

float3x3 LoadRot(RWByteAddressBuffer b, uint o)
{
    const float4 a = asfloat(b.Load4(o)), c = asfloat(b.Load4(o + 16));
    const float d = asfloat(b.Load(o + 32));
    return float3x3(a.xyz, float3(a.w, c.xy), float3(c.zw, d));
}
void StoreRot(RWByteAddressBuffer b, uint o, float3x3 m)
{
    b.Store4(o, asuint(float4(m[0], m[1].x)));
    b.Store4(o + 16, asuint(float4(m[1].yz, m[2].xy)));
    b.Store(o + 32, asuint(m[2].z));
}

// Current input pixel -> previous, from the rotation previous-eye <- current-eye (OpenVR axes:
// y up, -z forward). In tangent space (x right, y down, z forward) that is S R S, S = diag(1, -1, -1);
// H = K S R S K^-1 with K: tangents -> input pixels.
float3x3 Homography(float3x3 R)
{
    const float kx = PickGeo.x / (PickProj.y - PickProj.x), ky = PickGeo.y / (PickProj.w - PickProj.z);
    const float3 sg = float3(1, -1, -1);
    float3x3 A;
    [unroll] for (int i = 0; i < 3; ++i) A[i] = R[i] * sg[i] * sg;
    const float3x3 K = float3x3(kx, 0, -PickProj.x * kx, 0, ky, -PickProj.z * ky, 0, 0, 1);
    const float3x3 Ki = float3x3(1 / kx, 0, PickProj.x, 0, 1 / ky, PickProj.z, 0, 0, 1);
    const float3x3 H = mul(K, mul(A, Ki));
    return H / H[2][2];
}

[numthreads(1, 1, 1)]
void choose(uint3 id : SV_DispatchThreadID)
{
    const bool isNew = Ctrl.Load(4) != 0 || PickGeo.w >= 2;
    if (!isNew) return;   // (a repeat: prepare writes no motion)
    const bool have = PoseState.Load(0) != 0;
    const uint prevIdx = PoseState.Load(4);
    const float3x3 Rp = LoadRot(PoseState, 16);
    // the measured motion (current -> previous, input px) at the centre and halfway to each edge,
    // in GLOBAL's coordinates (X, Y in -1..1 across the picture)
    const uint mb = PickInfo.w * 64;
    const float4 m0 = asfloat(Model.Load4(mb)), m1 = asfloat(Model.Load4(mb + 16));
    const bool strong = m1.z > 4.0 && Ctrl.Load(0) == 0;
    const float2 pts[5] = { float2(0, 0), float2(-0.5, 0), float2(0.5, 0), float2(0, -0.5), float2(0, 0.5) };
    const uint expect = have ? prevIdx + 1 : PickInfo.z;
    int best = -1, nearest = -1;
    float bestCost = 1e30, bestErr = 0;
    [loop] for (uint i = 0; i < 8; ++i) {
        if (!(PickInfo.y & (1u << i))) continue;
        const uint c = PickInfo.x + i;
        if (have && (int)(c - prevIdx) < 0) continue;   // (never back in time: a reversed motion would fit)
        const int dist = abs((int)(c - expect));
        if (nearest < 0 || dist < abs((int)(PickInfo.x + (uint)nearest - expect))) nearest = (int)i;
        if (!have || !strong) continue;
        const float3x3 Rc = float3x3(PickRot[i * 3].xyz, PickRot[i * 3 + 1].xyz, PickRot[i * 3 + 2].xyz);
        const float3x3 H = Homography(mul(transpose(Rp), Rc));
        // GLOBAL is an affine fit and a rotation's motion is not affine (it grows towards the edges), so
        // compare like with like: the rotation's own least-squares affine over the picture (a 7x7 grid,
        // symmetric: no cross terms), then both at the five points.
        float2 c0 = 0, cx = 0, cy = 0;
        float sxx = 0;
        [loop] for (uint gy = 0; gy < 7; ++gy)
            [loop] for (uint gx = 0; gx < 7; ++gx) {
                const float2 X = float2(gx, gy) * (2.0 / 7.0) - (6.0 / 7.0);
                const float3 p = float3((X + 1) * 0.5 * PickGeo.xy, 1);
                const float3 q = mul(H, p);
                const float2 s = q.xy / q.z - p.xy;
                c0 += s; cx += s * X.x; cy += s * X.y;
                sxx += X.x * X.x;
            }
        c0 /= 49; cx /= sxx; cy /= sxx;   // (sum of X.y^2 over the grid equals sum of X.x^2)
        float e2 = 0;
        [unroll] for (uint k = 0; k < 5; ++k) {
            const float2 X = pts[k];
            const float2 head = c0 + cx * X.x + cy * X.y;
            const float2 meas = float2(m0.x + m0.y * X.x + m0.z * X.y, m0.w + m1.x * X.x + m1.y * X.y);
            const float2 r = head - meas;
            e2 += dot(r, r);
        }
        const float err = sqrt(e2 / 5);
        // (a still head: every candidate fits, the last frame's own too; keep the next frame. The last
        // frame stays a candidate: after a pick a frame early, the next frame may have no later one.)
        const float cost = err + 0.02 * dist;
        if (cost < bestCost) { bestCost = cost; best = (int)i; bestErr = err; }
    }
    uint use = 0;
    int pick = best;
    if (best < 0) {   // no fit possible: the candidate closest to the expected frame, with the flow
        pick = nearest;
        PickStats.InterlockedAdd(have && nearest >= 0 ? 40 : 44, 1u);
    } else if (bestErr > min(PickGeo.z, 0.15 + 0.3 * length(float2(m0.x, m0.w)))) {   // (no better than the flow's own precision)
        // The head does not explain this image (thumbstick turning, walking, a fast turn): the best of
        // the candidates is arbitrary, and kept it would hold the next frames to it. The time match's
        // frame instead, when known: the headset's frame offset there is steady.
        PickStats.InterlockedAdd(36, 1u);
        const uint t = PickInfo.z - PickInfo.x;
        if (t < 8 && (PickInfo.y & (1u << t))) pick = (int)t;
    } else {
        use = 1;
        PickStats.InterlockedAdd(32, 1u);
        PickStats.InterlockedAdd(48, (uint)(bestErr * 1000));
    }
    if (pick < 0) {   // no candidate known: start over at the next frame with a pose
        PoseState.Store(0, 0u);
        PoseState.Store(8, 0u);
        return;
    }
    const uint c = PickInfo.x + (uint)pick;
    PickStats.InterlockedAdd(clamp((int)(c - PickInfo.z) + 3, 0, 7) * 4, 1u);
    const float3x3 Rc = float3x3(PickRot[pick * 3].xyz, PickRot[pick * 3 + 1].xyz, PickRot[pick * 3 + 2].xyz);
    if (use) StoreRot(PoseState, 64, Homography(mul(transpose(Rp), Rc)));
    PoseState.Store(0, 1u);
    PoseState.Store(4, c);
    PoseState.Store(8, use);
    StoreRot(PoseState, 16, Rc);
}

float ClosestDepth(int2 cell)
{
    float best = 0;
    int distance = 9;
    [loop] for (int y=-2; y<=2; ++y) {
        [loop] for (int x=-2; x<=2; ++x) {
            const int2 at = cell + int2(x,y);
            const int d = x*x + y*y;
            if (d>=distance || any(at<0) || any(at>=int2(DepthInfo.yz))) continue;
            const float candidate = SceneDepth.Load(int4(at,0,0));
            if (candidate>0 && isfinite(candidate)) { best=candidate; distance=d; }
        }
    }
    return best;
}

groupshared uint gs_mirRegime[8][8];

[numthreads(8, 8, 1)]
void prepare(uint3 id : SV_DispatchThreadID, uint3 gt : SV_GroupThreadID)
{
    const bool inBounds = all(id.xy < SrcRect.zw);
    // (FlowInfo.w 2: the caller knows this is a new frame, first seen by DECIDE at an earlier draw)
    const bool isNew = Ctrl.Load(4) != 0 || FlowInfo.w >= 2;
    if (!isNew) {   // repeat of the last new frame: same colour (left in place), no motion
        if (inBounds) {
            Motion[id.xy] = 0;
            Bias[id.xy] = 0;
        }
        return;
    }
    if (inBounds) {
        float4 c = Source.Load(int4(SrcRect.xy + id.xy, Slices.x, 0));
        if (Slices.w == 1) c.rgb = LinearToSrgb(c.rgb);
        Colour[id.xy] = float4(saturate(c.rgb), 1);
    }
    if (Pose[0].w > 3.5) {   // motion 4: previous pixel q = z * G * p + g from the source camera's own depth
        bool activePx = inBounds;
        if (activePx && Fovea.z > 0 && Detect.w == 0) {
            const float2 inOverOut = float2(SrcRect.zw) / float2(OutRect.zw);
            const float2 minIn = Fovea.xy * inOverOut - 8.0;
            const float2 maxIn = (Fovea.xy + Fovea.zw) * inOverOut + 8.0;
            if (any(float2(id.xy) < minIn) || any(float2(id.xy) > maxIn)) {
                Motion[id.xy] = 0;
                Bias[id.xy] = 0;
                DepthOut[id.xy] = 0;
                activePx = false;
            }
        }
        float z = 0; uint zClass = 0;   // (zClass: v5's class of the depth sample, read before depthSearch rescales z)
        // (v11: the nearest depth sample, as the presentation warp reads it; v10 took the cell to the upper left)
        if (activePx && DepthInfo.w != 0) {
            const uint step = max(DepthInfo.x,1u);
            const int2 cell = int2(min((id.xy+step/2)/step,DepthInfo.yz-1));
            z = SceneDepth.Load(int4(cell,0,0));
            zClass = asuint(z) & 7u;
            if (Extra.y>0 && (!(z>0) || !isfinite(z))) z=ClosestDepth(cell);
        }
        const bool valid = activePx && z > 0 && isfinite(z);
        const float3 p = float3(float2(id.xy) + 0.5, 1.0);
        const float3x3 G = float3x3(Pose[0].xyz, Pose[1].xyz, Pose[2].xyz);
        float3 q = valid ? mul(G, p) * z + Motion4.xyz : mul(G, p);
        // Own-body motion (D4N1 class 1): head rotation only (1) or none (2), stopping hand smear during locomotion.
        bool ownBody = FoveaMore.y > 0.5 && valid && zClass == 1u;
        if (FoveaMore.y > 0.5 && valid && !ownBody && DepthInfo.w != 0) {
            const uint step = max(DepthInfo.x,1u);
            const int2 cell = int2(min((id.xy+step/2)/step,DepthInfo.yz-1));
            [unroll] for (int ny=-1; ny<=1; ++ny) [unroll] for (int nx=-1; nx<=1; ++nx) {
                const float zn = SceneDepth.Load(int4(clamp(cell+int2(nx,ny),int2(0,0),int2(DepthInfo.yz)-1),0,0));
                ownBody = ownBody || (zn > .06 && (asuint(zn) & 7u) == 1u);
            }
        }
        if (ownBody) q = FoveaMore.y > 1.5 ? p : mul(G, p);
        float2 m = activePx && q.z > 1e-5 ? (q.xy / q.z - p.xy) : float2(0, 0);
        // DLSSFLOW4 Mirror reflection motion & judder guard (class 2):
        // Two motion regimes coexist in mirrors: stationary reflected room (depth reprojection m is sub-pixel exact)
        // vs wearer's own reflection / moving reflections (head-rotation mRot is exact; depth parallax m is wrong-way).
        // Verify m via 5-tap depth disocclusion (>25%) + contrast-compensated 3x3 eye-to-eye check; fall back to mRot
        // if consistent, else reject. An 8x8 tile majority filter smooths isolated 1-px regime flips.
        float mirrorBias = 0;
        const float2 mDep = m;
        float2 mRot = m;
        uint mirReg = 0u;
        if (activePx && (NvofInfo.z & 2u) != 0 && valid && zClass == 2u && !ownBody && q.z > 1e-5 && VoteBound()) {
            const float3 qRot = mul(G, p);
            mRot = qRot.z > 1e-5 ? (qRot.xy / qRot.z - p.xy) : m;
            if (qRot.z > 1e-5) {
                mirReg = 1u;
                const float2 invSz = 1.0 / float2(SrcRect.zw);
                float3 meanN = 0, minN = 1, maxN = 0;
                bool mBorder = any(id.xy < 2u) || any(id.xy >= SrcRect.zw - 2u);
                [unroll] for (int dy = -1; dy <= 1; ++dy)
                    [unroll] for (int dx = -1; dx <= 1; ++dx) {
                        const float4 n = Source.Load(int4(SrcRect.xy + clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), int2(SrcRect.zw) - 1), Slices.x, 0));
                        mBorder = mBorder || (n.a == 0 && all(n.rgb == 0));
                        const float3 cn = Slices.w == 1 ? LinearToSrgb(n.rgb) : saturate(n.rgb);
                        meanN += cn; minN = min(minN, cn); maxN = max(maxN, cn);
                    }
                meanN /= 9.0;
                if (!mBorder) {
                    const float3 spanN = maxN - minN;
                    const float edgeContrast = max(spanN.r, max(spanN.g, spanN.b));
                    uint pdw, pdh; PrevDepth.GetDimensions(pdw, pdh);
                    const bool havePrevDepth = pdw > 0 && pdh > 0;
                    const float curInvZ = saturate(Motion4.w / z);

                    const float2 prevDep = p.xy + m;
                    const bool insideDep = all(prevDep >= 2.0) && all(prevDep <= float2(SrcRect.zw) - 2.0) && !MaskedAt(int2(floor(prevDep)));
                    bool badDep = !insideDep;
                    if (insideDep) {
                        float3 pDep = 0;
                        [unroll] for (int dy = -1; dy <= 1; ++dy)
                            [unroll] for (int dx = -1; dx <= 1; ++dx)
                                pDep += PrevColour.SampleLevel(LinearClamp, (prevDep + float2(dx, dy)) * invSz, 0).rgb;
                        pDep /= 9.0;
                        const float3 dd = abs(meanN - pDep);
                        const float effDep = max(0.0, max(dd.r, max(dd.g, dd.b)) - 0.20 * edgeContrast);
                        bool disoccDep = false;
                        if (havePrevDepth) {
                            const int2 pc = clamp(int2(floor(prevDep)), int2(1, 1), int2(pdw, pdh) - 2);
                            const float d0 = PrevDepth.Load(int3(pc, 0));
                            const float d1 = PrevDepth.Load(int3(pc + int2(-1, 0), 0));
                            const float d2 = PrevDepth.Load(int3(pc + int2(1, 0), 0));
                            const float d3 = PrevDepth.Load(int3(pc + int2(0, -1), 0));
                            const float d4 = PrevDepth.Load(int3(pc + int2(0, 1), 0));
                            const float bestDiff = min(abs(curInvZ - d0), min(min(abs(curInvZ - d1), abs(curInvZ - d2)), min(abs(curInvZ - d3), abs(curInvZ - d4))));
                            disoccDep = d0 > 1e-5 && (bestDiff / max(curInvZ, 1e-4)) > 0.25;
                        }
                        badDep = disoccDep || effDep > 0.035;
                    }
                    if (badDep) {
                        bool goodRot = false;
                        if (length(m - mRot) > 0.5) {
                            const float2 prevRot = p.xy + mRot;
                            const bool insideRot = all(prevRot >= 2.0) && all(prevRot <= float2(SrcRect.zw) - 2.0) && !MaskedAt(int2(floor(prevRot)));
                            if (insideRot) {
                                float3 pRot = 0;
                                [unroll] for (int dy = -1; dy <= 1; ++dy)
                                    [unroll] for (int dx = -1; dx <= 1; ++dx)
                                        pRot += PrevColour.SampleLevel(LinearClamp, (prevRot + float2(dx, dy)) * invSz, 0).rgb;
                                pRot /= 9.0;
                                const float3 dr = abs(meanN - pRot);
                                const float effRot = max(0.0, max(dr.r, max(dr.g, dr.b)) - 0.20 * edgeContrast);
                                bool disoccRot = false;
                                if (havePrevDepth) {
                                    const int2 pc = clamp(int2(floor(prevRot)), int2(1, 1), int2(pdw, pdh) - 2);
                                    const float d0 = PrevDepth.Load(int3(pc, 0));
                                    const float d1 = PrevDepth.Load(int3(pc + int2(-1, 0), 0));
                                    const float d2 = PrevDepth.Load(int3(pc + int2(1, 0), 0));
                                    const float d3 = PrevDepth.Load(int3(pc + int2(0, -1), 0));
                                    const float d4 = PrevDepth.Load(int3(pc + int2(0, 1), 0));
                                    const float bestDiff = min(abs(curInvZ - d0), min(min(abs(curInvZ - d1), abs(curInvZ - d2)), min(abs(curInvZ - d3), abs(curInvZ - d4))));
                                    disoccRot = d0 > 1e-5 && (bestDiff / max(curInvZ, 1e-4)) > 0.25;
                                }
                                goodRot = !disoccRot && effRot <= 0.030;
                            }
                        }
                        if (goodRot) {
                            m = mRot;
                            mirReg = 2u;
                        } else {
                            m = float2(-4096, -4096);
                            mirrorBias = 0.85;
                            mirReg = 3u;
                        }
                    }
                }
            }
        }
        gs_mirRegime[gt.y][gt.x] = mirReg;
        GroupMemoryBarrierWithGroupSync();
        if (!activePx) return;
        if (mirReg != 0u) {
            uint c1 = 0u, c2 = 0u, c3 = 0u, sameC = 0u;
            [unroll] for (int ny = -1; ny <= 1; ++ny)
                [unroll] for (int nx = -1; nx <= 1; ++nx) {
                    const uint r = gs_mirRegime[clamp(int(gt.y) + ny, 0, 7)][clamp(int(gt.x) + nx, 0, 7)];
                    c1 += (r == 1u) ? 1u : 0u;
                    c2 += (r == 2u) ? 1u : 0u;
                    c3 += (r == 3u) ? 1u : 0u;
                    sameC += (r == mirReg) ? 1u : 0u;
                }
            const uint mirTotal = c1 + c2 + c3;
            if (mirTotal >= 5u && sameC <= 2u) {
                if (c1 >= c2 && c1 >= c3) { m = mDep; mirrorBias = 0; }
                else if (c2 >= c1 && c2 >= c3) { m = mRot; mirrorBias = 0; }
                else { m = float2(-4096, -4096); mirrorBias = 0.85; }
            }
        }
        float ui = 0;
        if (FoveaMore.z > 0) {
            uint ey = UiRect.y + id.y; if (UiRect.z != 0) ey = UiRect.w - 1 - ey;
            ui = saturate(UiMask.Load(int4(UiRect.x + id.x, ey, 0, 0)));
        }
        float bias = mirrorBias;
        // Goal 2026-11-20 (motionBias): where this frame's eye disagrees with the previous eye at the place the camera's
        // motion says this pixel was, something moved by itself (a hand, an avatar) and DLSS's history there is wrong.
        // 3x3 means one input pixel apart hide the two frames' different jitter phases and the eye's aliasing. Unlike the
        // first-tick fill's test (sharp DLSS output against the soft eye), both sides are eye frames, so still detail
        // does not trigger it. DLSS then leans on this frame's colour there (the bias-current-colour mask).
        // (with motionBias off but movingSharpen on, the mask is written unscaled for the store pass and NGX does not get it)
        if ((Detect.x > 0 || Detect.w > 0 || Extra.z > 0) && q.z > 1e-5) {
            const float2 prev = p.xy + m;   // the previous frame's pixel centre (input px)
            const bool inside = all(prev >= 1) && all(prev <= float2(SrcRect.zw) - 1);
            bool masked = !inside;
            float3 meanN = 0, meanP = 0, minN = 1, maxN = 0;
            [unroll] for (int dy = -1; dy <= 1; ++dy)
                [unroll] for (int dx = -1; dx <= 1; ++dx) {
                    const int2 at = int2(id.xy) + int2(dx, dy);
                    const float4 n = Source.Load(int4(SrcRect.xy + clamp(at, int2(0, 0), int2(SrcRect.zw) - 1), Slices.x, 0));
                    masked = masked || (n.a == 0 && all(n.rgb == 0)) || MaskedAt(int2(floor(prev + float2(dx, dy))));
                    const float3 cn = Slices.w == 1 ? LinearToSrgb(n.rgb) : saturate(n.rgb);
                    meanN += cn; minN = min(minN, cn); maxN = max(maxN, cn);
                    meanP += PrevColour.SampleLevel(LinearClamp, (prev + float2(dx, dy)) / float2(SrcRect.zw), 0).rgb;
                }
            const float3 delta = abs(meanN - meanP) / 9;
            const float diff = max(delta.r, max(delta.g, delta.b));
            // Contrast-tolerant motion reject: half-res jittered static high-contrast edges (text, pipes, thin lines)
            // shift the 3x3 mean by up to ~0.18 * local contrast. Subtracting 0.20 * local contrast preserves DLSS
            // temporal AA on static edges while keeping full rejection on moving bodies (backed by D4N1 depth jump).
            const float3 spanN = maxN - minN;
            const float edgeContrast = max(spanN.r, max(spanN.g, spanN.b));
            const float effDiff = max(0.0, diff - 0.20 * edgeContrast);
            float moved = masked ? 0 : saturate((effDiff - Detect.y) / Detect.z);
            // Depth-disocclusion fusion (2026-12-03): catches dark avatars moving over dark walls even when RGB diff is small,
            // and is 100% immune to postprocessing film grain. Uses min over 5-tap cross to tolerate sub-pixel jitter.
            if (!masked && valid) {
                uint pdw, pdh; PrevDepth.GetDimensions(pdw, pdh);
                if (pdw > 0 && pdh > 0) {
                    const float curInvZ = saturate(Motion4.w / z);
                    const int2 pc = clamp(int2(floor(prev)), int2(1, 1), int2(pdw, pdh) - 2);
                    const float d0 = PrevDepth.Load(int3(pc, 0));
                    const float d1 = PrevDepth.Load(int3(pc + int2(-1, 0), 0));
                    const float d2 = PrevDepth.Load(int3(pc + int2(1, 0), 0));
                    const float d3 = PrevDepth.Load(int3(pc + int2(0, -1), 0));
                    const float d4 = PrevDepth.Load(int3(pc + int2(0, 1), 0));
                    const float bestDiff = min(abs(curInvZ - d0), min(min(abs(curInvZ - d1), abs(curInvZ - d2)), min(abs(curInvZ - d3), abs(curInvZ - d4))));
                    const float relJump = bestDiff / max(curInvZ, 1e-4);
                    // Only fire when previous depth was valid (>0) and jumped by >25% (e.g. avatar moving over background)
                    if (d0 > 1e-5 && relJump > 0.25) moved = max(moved, saturate((relJump - 0.25) / 0.25));
                }
            }
            if (!masked && (Detect.x > 0 || Detect.w > 0)) bias = max(bias, (Detect.x > 0 ? Detect.x : 1.0) * moved);
            if (Extra.z > 0 && moved >= Extra.z) m = float2(-4096, -4096);
        }
        // Depth-only motion bias (motionReject == 25, NvofInfo.z bit 2): raises bias on interior
        // foreground depth-advance jumps (>25% closer than 5-tap PrevDepth) without nuking MVs,
        // cutting moving-avatar smear with zero static sparkle.
        if ((NvofInfo.z & 4u) != 0 && valid && zClass == 0u && !ownBody && q.z > 1e-5) {
            const float2 prevD = p.xy + m;
            if (all(prevD >= 2.0) && all(prevD <= float2(SrcRect.zw) - 2.0) && !MaskedAt(int2(floor(prevD)))) {
                uint pdw, pdh; PrevDepth.GetDimensions(pdw, pdh);
                if (pdw > 0 && pdh > 0 && DepthInfo.w != 0) {
                    const uint step = max(DepthInfo.x, 1u);
                    const int2 cell = int2(min((id.xy + step / 2) / step, DepthInfo.yz - 1));
                    const int2 dMax = int2(DepthInfo.yz) - 1;
                    const float zL = SceneDepth.Load(int4(clamp(cell + int2(-1, 0), int2(0, 0), dMax), 0, 0));
                    const float zR = SceneDepth.Load(int4(clamp(cell + int2(1, 0), int2(0, 0), dMax), 0, 0));
                    const float zU = SceneDepth.Load(int4(clamp(cell + int2(0, -1), int2(0, 0), dMax), 0, 0));
                    const float zD = SceneDepth.Load(int4(clamp(cell + int2(0, 1), int2(0, 0), dMax), 0, 0));
                    uint interior = 0u;
                    interior += (zL > 0 && abs(zL - z) <= 0.15 * max(z, zL)) ? 1u : 0u;
                    interior += (zR > 0 && abs(zR - z) <= 0.15 * max(z, zR)) ? 1u : 0u;
                    interior += (zU > 0 && abs(zU - z) <= 0.15 * max(z, zU)) ? 1u : 0u;
                    interior += (zD > 0 && abs(zD - z) <= 0.15 * max(z, zD)) ? 1u : 0u;
                    if (interior >= 3u) {
                        const float curInvZ = saturate(Motion4.w / z);
                        const int2 pc = clamp(int2(floor(prevD)), int2(1, 1), int2(pdw, pdh) - 2);
                        const float d0 = PrevDepth.Load(int3(pc, 0));
                        const float d1 = PrevDepth.Load(int3(pc + int2(-1, 0), 0));
                        const float d2 = PrevDepth.Load(int3(pc + int2(1, 0), 0));
                        const float d3 = PrevDepth.Load(int3(pc + int2(0, -1), 0));
                        const float d4 = PrevDepth.Load(int3(pc + int2(0, 1), 0));
                        const float maxPrevInvZ = max(d0, max(max(d1, d2), max(d3, d4)));
                        if (d0 > 1e-5 && curInvZ > maxPrevInvZ * 1.25) bias = max(bias, 0.85);
                    }
                }
            }
        }
        if (FoveaMore.z > 0) {   // overlay 2: world-anchored UI, screen-fixed HUD, or Personal Mirror reflection
            bias = max(bias, FoveaMore.z * ui);
            if (ui > 0.5) {
                if (VoteBound()) {
                    const float2 invSz = 1.0 / float2(SrcRect.zw);
                    float3 curMean = 0, minN = 1, maxN = 0;
                    [unroll] for (int dy = -1; dy <= 1; ++dy)
                        [unroll] for (int dx = -1; dx <= 1; ++dx) {
                            const float4 n = Source.Load(int4(SrcRect.xy + clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), int2(SrcRect.zw) - 1), Slices.x, 0));
                            const float3 cn = Slices.w == 1 ? LinearToSrgb(n.rgb) : saturate(n.rgb);
                            curMean += cn; minN = min(minN, cn); maxN = max(maxN, cn);
                        }
                    curMean /= 9.0;
                    const float3 spanN = maxN - minN;
                    const float edgeContrast = max(spanN.r, max(spanN.g, spanN.b));

                    const float2 prevCam = p.xy + m;
                    const bool insideCam = q.z > 1e-5 && all(prevCam >= 2.0) && all(prevCam <= float2(SrcRect.zw) - 2.0) && !MaskedAt(int2(floor(prevCam)));
                    float effCam = 1.0;
                    if (insideCam) {
                        float3 pCam = 0;
                        [unroll] for (int dy = -1; dy <= 1; ++dy)
                            [unroll] for (int dx = -1; dx <= 1; ++dx)
                                pCam += PrevColour.SampleLevel(LinearClamp, (prevCam + float2(dx, dy)) * invSz, 0).rgb;
                        const float3 dc = abs(curMean - pCam / 9.0);
                        effCam = max(0.0, max(dc.r, max(dc.g, dc.b)) - 0.20 * edgeContrast);
                    }
                    float3 pFix = 0;
                    [unroll] for (int dy = -1; dy <= 1; ++dy)
                        [unroll] for (int dx = -1; dx <= 1; ++dx)
                            pFix += PrevColour.SampleLevel(LinearClamp, (p.xy + float2(dx, dy)) * invSz, 0).rgb;
                    const float3 df = abs(curMean - pFix / 9.0);
                    const float effFix = max(0.0, max(df.r, max(df.g, df.b)) - 0.20 * edgeContrast);

                    if (insideCam && effCam <= 0.035 && effCam <= effFix + 0.005) {
                        // World-anchored menu matches camera motion m: keep m for 2x DLSS.
                    } else if (effFix <= 0.030) {
                        m = float2(0, 0);
                    } else {
                        m = float2(-4096, -4096);
                        bias = max(bias, 0.85 * ui);
                    }
                } else if (FoveaMore.z >= 0.5) {
                    m = float2(-4096, -4096);
                }
            }
        }
        Motion[id.xy] = q.z > 1e-5 && all(isfinite(m)) ? m : float2(0, 0);
        Bias[id.xy] = bias;
        DepthOut[id.xy] = valid ? saturate(Motion4.w / z) : 0;
        return;
    }
    if (!inBounds) return;
    // same lookup as vrupscale's ACCUM: the L2 cell grid, bilinear between cell centres
    const float2 uv = (float2(id.xy) + 0.5) * 0.25 / FlowInfo.xy;
    const float4 f = Flow2.SampleLevel(LinearClamp, float3(uv, Slices.y), 0);
    float2 mv = f.xy;
    // w is a classification, not a probability: bilinear interpolation must not turn a
    // mixture containing local object motion into a head-only vector. Require an entirely
    // global footprint (allowing texture-filter rounding), then check the local agreement.
    if (Pose[0].w > 2.5 || f.w >= 0.999) {   // (f.w: the cell follows the global model)
        float3x3 H = float3x3(Pose[0].xyz, Pose[1].xyz, Pose[2].xyz);
        bool use = Pose[0].w > 2.5 || (Pose[0].w > 0.5 && Pose[0].w < 1.5);
        if (Pose[0].w > 1.5 && PoseState.Load(8) != 0) {
            H = LoadRot(PoseState, 64);
            use = true;
        }
        if (use) {
            const float3 p = float3(float2(id.xy) + 0.5, 1.0);
            const float3 q = mul(H, p);
            const float2 head = q.xy / q.z - p.xy;
            // A global affine fit is not proof of rotation: translation/parallax and
            // thumbstick motion can also be global. Keep measured flow where the pose
            // disagrees by more than half an input pixel, or projects behind the camera.
            if (q.z > 1e-5 && all(isfinite(head)) && (Pose[0].w > 2.5 || length(head - mv) <= 0.5))
                mv = head;
        }
    }
    Motion[id.xy] = mv;
    Bias[id.xy] = FlowInfo.z * (1.0 - saturate(f.z));
}

Texture2D<float4>         Result : register(t0);
Texture2D<float>          MovingMask : register(t1);   // movingSharpen: prepare's bias texture (DLSS input size)
ByteAddressBuffer         CtrlS  : register(t2);
Texture2D<float4>         Input  : register(t3);   // 2026-11-30 foveate: prepare's colour input (DLSS input size)
RWTexture2DArray<float4>  Proxy  : register(u0);
#include "rcas.hlsli"

// 2026-11-30 foveate (Fovea.z > 0): DLSS wrote only the rectangle Fovea (output px). Outside it, and in its first FoveaInfo.x
// pixels, the picture is a Catmull-Rom upscale of the colour input with the input's jitter (FoveaInfo.zw) taken out; over
// the next FoveaInfo.y pixels it blends to DLSS.
float3 CatmullRom(float2 pos, float2 size)   // pos in input texels (centres at i + 0.5); 9 bilinear taps
{
    const float2 t = floor(pos - 0.5) + 0.5, f = pos - t;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f),
                 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2, u0 = (t - 1.0) / size, u3 = (t + 2.0) / size, u12 = (t + w2 / w12) / size;
    float3 c = 0;
    c += Input.SampleLevel(LinearClamp, float2(u0.x, u0.y), 0).rgb * w0.x * w0.y;
    c += Input.SampleLevel(LinearClamp, float2(u12.x, u0.y), 0).rgb * w12.x * w0.y;
    c += Input.SampleLevel(LinearClamp, float2(u3.x, u0.y), 0).rgb * w3.x * w0.y;
    c += Input.SampleLevel(LinearClamp, float2(u0.x, u12.y), 0).rgb * w0.x * w12.y;
    c += Input.SampleLevel(LinearClamp, float2(u12.x, u12.y), 0).rgb * w12.x * w12.y;
    c += Input.SampleLevel(LinearClamp, float2(u3.x, u12.y), 0).rgb * w3.x * w12.y;
    c += Input.SampleLevel(LinearClamp, float2(u0.x, u3.y), 0).rgb * w0.x * w3.y;
    c += Input.SampleLevel(LinearClamp, float2(u12.x, u3.y), 0).rgb * w12.x * w3.y;
    c += Input.SampleLevel(LinearClamp, float2(u3.x, u3.y), 0).rgb * w3.x * w3.y;
    return saturate(c);
}

float FoveaWeight(int2 p)
{
    if (Fovea.z <= 0) return 1;
    const float2 c = float2(p) + 0.5, a = c - Fovea.xy, b = Fovea.xy + Fovea.zw - c;
    return saturate((min(min(a.x, a.y), min(b.x, b.y)) - FoveaInfo.x) / FoveaInfo.y);
}

float3 ResultAt(int2 p)
{
    p = clamp(p, int2(0, 0), int2(OutRect.zw) - 1);
    const float w = FoveaWeight(p);
    const float3 d = w > 0 ? Result.Load(int3(p, 0)).rgb : 0;
    if (w >= 1) return d;
    const float2 pos = (float2(p) + 0.5) * float2(SrcRect.zw) / float2(OutRect.zw) - FoveaInfo.zw;
    return lerp(CatmullRom(pos, float2(SrcRect.zw)), d, w);
}

groupshared float3 gs_store[10][10];

[numthreads(8, 8, 1)]
void store(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    if (CtrlS.Load(4) == 0 && FlowInfo.w == 0) return;   // an old frame keeps the proxy it has
    if (Extra.x > 0 || Detect.w > 0) {
        [unroll] for (uint idx = gi; idx < 100u; idx += 64u) {
            int2 lp = int2(idx % 10u, idx / 10u);
            gs_store[lp.y][lp.x] = ResultAt(int2(gid.xy * 8u) + lp - int2(1, 1));
        }
        GroupMemoryBarrierWithGroupSync();
        if (any(id.xy >= OutRect.zw)) return;
        float3 e = gs_store[gtid.y + 1u][gtid.x + 1u];
        // Goal 2026-11-20 (movingSharpen, Detect.w): DLSS leaves a moving hand soft on its own frame (clip moving-region
        // gradient 0.60 to 0.77); sharpen only where prepare's eye-against-previous-eye test fired.
        float strength = Extra.x;
        if (Detect.w > 0) {
            const float m = MovingMask.SampleLevel(LinearClamp, (float2(id.xy) + 0.5) / float2(OutRect.zw), 0);
            strength = min(strength + Detect.w * saturate(Detect.x > 0 ? m / Detect.x : m), 1.0);
        }
        if (strength > 0) {   // RCAS: the strongest negative lobe that cannot clip, on the cross neighbours
            const float3 b = gs_store[gtid.y][gtid.x + 1u], d = gs_store[gtid.y + 1u][gtid.x],
                         f = gs_store[gtid.y + 1u][gtid.x + 2u], h = gs_store[gtid.y + 2u][gtid.x + 1u];
            e = Rcas(e, b, d, f, h, strength);
        }
        Proxy[uint3(OutRect.xy + id.xy, Slices.z)] = float4(e, 1);
    } else {
        if (any(id.xy >= OutRect.zw)) return;
        float3 e = ResultAt(int2(id.xy));
        Proxy[uint3(OutRect.xy + id.xy, Slices.z)] = float4(e, 1);
    }
}

