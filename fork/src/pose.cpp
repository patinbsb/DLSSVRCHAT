// (fork) Pose probe: does the HMD pose the game rendered each frame with predict the image motion
// vrupscale measures? If it does to a small fraction of a pixel, head motion between frames is a
// known subpixel shift, and motion vectors made from the pose would let DLSS use it as jitter.
//
// The dashboard app writes SteamVR's per-frame render poses into a shared ring (pose_shared.h). For
// each new frame of a stream (TemporalPollNewFrames) this takes vrupscale's global motion fit at
// the picture's centre (the GLOBAL pass: current -> previous, input pixels), matches the frame to
// the latest pose the game submitted before the compositor drew it, and predicts the same shift
// from the rotation between this frame's pose and the previous new frame's (translation, which
// needs depth, is left out). The match may be off by a few frames (the headset showed +2), so the
// prediction is also made with the poses k frames later or earlier (k = -1..+5); the alignment is
// the k whose prediction correlates most strongly with the measurement, either sign (a sign error
// must show as a negative slope, not hide behind another k).
// Statistics per k use the frames where both shifts are under kClip px (fast turns, where the flow
// loses track, and bad pose entries count as outliers instead): median residual, the share under
// 0.1 px, rms and slope; a frame also counts as an outlier when its residual is over kOutlier px.
// Logged as pose: lines (the first frames one by one, then a summary every 2 s per eye).
//
// PoseMotion (motion=pose) turns the same rotation into DLSS's motion: for the frame the compositor
// shows now (matched by time, then poseFrames on), the homography from each current input pixel to
// where its direction was in the history's last frame. Logged as pose motion: lines every 2 s, with
// how far the matched frame moved on since the history's last one (1 is right for a game at full
// rate; 0 and 2 together is the match flipping between neighbours).
// The match uses the vsync time of the game's frames ([dlss] poseMatch=vsync) or their submit time,
// the same for the probe, so the probe's alignment is the one PoseMotion needs: with poseFrames=auto
// it takes the probe's (a window of both eyes agreeing, at least 60 frames each, median under 0.5 px).
#include "internal.h"
#include "pose_shared.h"
#include "motion_trace_shared.h"
#include "../../src/dlss_bridge.h"

#include <math.h>
#include <string.h>
#include <algorithm>
#include <vector>

namespace vu {
namespace {

constexpr int kOffsets = 7, kMid = 1;   // k = -1..+5
constexpr float kClip = 8.0f, kOutlier = 2.0f;
constexpr double kWaitSec = 0.25;       // a frame waits this long for the poses after it to arrive
constexpr int kFrameLines = 48;         // frames logged one by one

struct Pending {
    int side;
    UINT w, h;
    double drawSec;
    float mx, my, weight;
};

// Frame tracking ([dlss] poseTrack): a history's next new frame is the next game frame; the time
// match's frame (e) only moves it when the two disagree steadily (a smoothed difference over 0.6
// frames), or start it over when they are more than a few frames apart. Without it, e as it is.
struct Track {
    bool have = false;
    uint32_t idx = 0, raw = 0;   // the frame chosen last, and e then
    float bias = 0;
};
uint32_t g_trackResyncs = 0;

uint32_t TrackNext(Track &t, uint32_t e)
{
    if (!g_cfg.dlssPoseTrack || !t.have || (int64_t)e - (int64_t)t.idx > 4 || (int64_t)e < (int64_t)t.idx - 3) {
        t.have = true;
        t.idx = t.raw = e;
        t.bias = 0;
        return e;
    }
    uint32_t c = t.idx + 1;
    t.bias = 0.85f * t.bias + 0.15f * (float)((int64_t)e - (int64_t)c);
    if (fabsf(t.bias) > 0.6f) {
        c = (uint32_t)((int64_t)c + (t.bias > 0 ? 1 : -1));
        t.bias = 0;
        ++g_trackResyncs;
    }
    t.idx = c;
    t.raw = e;
    return c;
}

struct StreamState {
    int key = -1;                // stream id * 2 + slice
    uint32_t prevIndex = 0;      // the previous new frame's pose
    bool havePrev = false;
    Track track;
};

struct Acc {
    uint32_t n = 0;
    // per k, over its inliers
    uint32_t in[kOffsets] = {}, out[kOffsets] = {};
    double ex2[kOffsets] = {}, ey2[kOffsets] = {};   // squared residuals
    double pxm[kOffsets] = {}, ppx[kOffsets] = {}, pym[kOffsets] = {}, ppy[kOffsets] = {}, mxx[kOffsets] = {}, myy[kOffsets] = {};
    std::vector<float> res[kOffsets];   // |residual|, inliers and large residuals
    std::vector<float> meas, pred;      // |shift| at k = 0
    uint32_t unmatched = 0, noPrev = 0;
};

HANDLE g_map = nullptr;
const VuPoseShared *g_ps = nullptr;
LONGLONG g_lastTry = 0, g_windowStart = 0;
bool g_announced = false;
int g_frameLines = 0;
std::vector<Pending> g_pending;
std::vector<int> g_pendingKey;
StreamState g_streams[16];
Acc g_acc[2];

// PoseMotion: per DLSS history, the pose of its last frame
struct MotionState {
    uint64_t key = ~0ull;
    bool have = false;
    uint32_t index = 0;
    VuPoseEntry pose = {};
    Track track;
};
MotionState g_motion[16];
// evaluations since the last log: with the pose, and with the flow because: no feed, not the first
// draw, the frame not published yet, the history's first frame, the same frame again
uint32_t g_mUsed, g_mNoFeed, g_mLate, g_mAhead, g_mFirst, g_mSame;
uint32_t g_mTotals[6];   // (test hook) the same, never reset by the log
uint32_t g_pickWith, g_pickNoFeed, g_pickNoMatch;   // posePick: evaluations given candidates, or not
// At first draws: how many frames the frame shown (matched + poseFrames) is past the newest the feed
// has, -2 or less, -1, ..., +4 or more (0: the newest is the one shown; > 0: not published yet)
constexpr int kAheadMin = -2, kAheadBins = 7;
uint32_t g_mAheadHist[kAheadBins];
// The frame step between a history's evaluations with a pose: <= -1, 0, 1, 2, 3, >= 4
constexpr int kStepMin = -1, kStepBins = 6;
uint32_t g_mStepHist[kStepBins];
uint32_t g_mNoOffset;   // poseFrames=auto and the probe has no alignment yet
uint32_t g_mPhaseHist[10];   // where first draws fall between vsyncs (tenths of a period, unshifted)
int g_autoFrames = -99; // the probe's alignment (-99: none yet)

bool Open(LONGLONG now)
{
    if (g_ps) {
        if (g_ps->magic == kVuPoseMagic && g_ps->layout == kVuPoseLayout) return true;
        UnmapViewOfFile(g_ps);
        CloseHandle(g_map);
        g_ps = nullptr;
        g_map = nullptr;
    }
    if (now - g_lastTry < g_qpf.QuadPart) return false;   // once a second
    g_lastTry = now;
    g_map = OpenFileMappingW(FILE_MAP_READ, FALSE, VU_POSE_NAME);
    if (!g_map) return false;
    g_ps = (const VuPoseShared *)MapViewOfFile(g_map, FILE_MAP_READ, 0, 0, sizeof(VuPoseShared));
    if (!g_ps || g_ps->magic != kVuPoseMagic || g_ps->layout != kVuPoseLayout || g_ps->size != sizeof(VuPoseShared)) {
        if (g_ps) UnmapViewOfFile(g_ps);
        CloseHandle(g_map);
        g_ps = nullptr;
        g_map = nullptr;
        return false;
    }
    if (!g_announced) LOGI("pose: feed from the dashboard app (pid %u) found", g_ps->pid);
    g_announced = true;
    return true;
}

bool ReadEntry(uint32_t index, VuPoseEntry &out)
{
    const VuPoseEntry &e = g_ps->e[index % kVuPoseRing];
    for (int tries = 0; tries < 4; ++tries) {
        const int32_t a = e.seq;
        if (a & 1) continue;
        MemoryBarrier();
        memcpy((void *)&out, (const void *)&e, sizeof(out));
        MemoryBarrier();
        if (e.seq == a) return out.frameIndex == index && out.valid;
    }
    return false;
}

// The latest frame the game submitted before t (seconds), searching back from the newest.
bool LatestBefore(double t, uint32_t &index, uint32_t &newest);

MotionState &Motion(uint64_t key)
{
    for (auto &m : g_motion)
        if (m.key == key) return m;
    static int next = 0;
    MotionState &m = g_motion[next++ % 16];
    m = MotionState{};
    m.key = key;
    return m;
}

// The vsync period: the smallest step between the vsync times of the newest listed frames (a game
// at the headset's rate steps one period a frame); 0 until two are listed
double VsyncPeriod(uint32_t newest)
{
    double period = 0, last = 0;
    bool have = false;
    for (uint32_t k = 0, n = 0; k < 64 && k <= newest && n < 12; ++k) {
        VuPoseEntry e;
        if (!ReadEntry(newest - k, e) || e.vsyncSec >= 1e299) continue;
        if (have && last - e.vsyncSec > 1e-4 && (period == 0 || last - e.vsyncSec < period)) period = last - e.vsyncSec;
        last = e.vsyncSec;
        have = true;
        ++n;
    }
    return period;
}

// Where t falls between vsyncs, 0..1 (pose motion's histogram; < 0: not known)
double g_lastPhase = -1;

// The latest frame whose time is before t: with poseMatch=vsync, before t shifted by posePhase of a
// vsync period. Unshifted, t fell right at the boundary between two frames (the dashboard app's
// clock offset comes from when frames are listed, which is about when the compositor draws): the
// match flipped between neighbours for about two frames in five. Half a period puts it mid-frame.
bool LatestBefore(double t, uint32_t &index, uint32_t &newest)
{
    newest = 0;
    for (uint32_t i = 0; i < kVuPoseRing; ++i) newest = std::max(newest, g_ps->e[i].frameIndex);
    double shifted = t;
    g_lastPhase = -1;
    if (g_cfg.dlssPoseVsync) {
        const double period = VsyncPeriod(newest);
        if (period > 0) shifted = t + g_cfg.dlssPosePhase * period;
        for (uint32_t k = 0; period > 0 && k < 64 && k <= newest; ++k) {   // the phase of t against the newest listed vsync
            VuPoseEntry e;
            if (!ReadEntry(newest - k, e) || e.vsyncSec >= 1e299) continue;
            const double x = (t - (e.vsyncSec + g_ps->clockOffset)) / period;
            g_lastPhase = x - floor(x);
            break;
        }
    }
    for (uint32_t k = 0; k < kVuPoseRing - 8 && k <= newest; ++k) {
        VuPoseEntry e;
        if (!ReadEntry(newest - k, e)) continue;
        if ((g_cfg.dlssPoseVsync ? e.vsyncSec : e.submitSec) + g_ps->clockOffset <= shifted) {
            index = newest - k;
            return true;
        }
    }
    return false;
}

// R = Rprev^T * Reye-to-world change: the current eye's centre direction in the previous eye, projected.
// Returns the shift current -> previous in input pixels (x right, y down).
bool Predict(const VuPoseEntry &cur, const VuPoseEntry &prev, int side, UINT w, UINT h, float &dx, float &dy)
{
    const float *pr = g_ps->eyeProj[side];
    const float l = pr[0], r = pr[1], t = pr[2], b = pr[3];
    if (!(r > l) || !(b > t)) return false;
    const float(*E)[4] = g_ps->eyeToHead[side];
    double Rc[3][3], Rp[3][3];   // eye to world rotations
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            Rc[i][j] = Rp[i][j] = 0;
            for (int k = 0; k < 3; ++k) {
                Rc[i][j] += cur.pose[i][k] * E[k][j];
                Rp[i][j] += prev.pose[i][k] * E[k][j];
            }
        }
    // the picture's centre: tangents (x right, y down), as a direction (OpenVR: y up, -z forward)
    const double tx = 0.5 * (l + r), ty = 0.5 * (t + b);
    const double d[3] = { tx, -ty, -1.0 };
    double wv[3], v[3];
    for (int i = 0; i < 3; ++i) wv[i] = Rc[i][0] * d[0] + Rc[i][1] * d[1] + Rc[i][2] * d[2];
    for (int i = 0; i < 3; ++i) v[i] = Rp[0][i] * wv[0] + Rp[1][i] * wv[1] + Rp[2][i] * wv[2];
    if (v[2] > -1e-6) return false;
    const double px = v[0] / -v[2], py = -v[1] / -v[2];
    dx = (float)((px - tx) / (r - l) * w);
    dy = (float)((py - ty) / (b - t) * h);
    return true;
}

StreamState &State(int key)
{
    for (auto &s : g_streams)
        if (s.key == key) return s;
    static int next = 0;
    StreamState &s = g_streams[next++ % 16];
    s = StreamState{};
    s.key = key;
    return s;
}

// The k whose prediction correlates most strongly with the measurement (|r| on x plus |r| on y)
int Best(const Acc &a)
{
    int best = kMid;
    double top = -1;
    for (int k = 0; k < kOffsets; ++k) {
        const double rx = a.ppx[k] > 0 && a.mxx[k] > 0 ? fabs(a.pxm[k]) / sqrt(a.ppx[k] * a.mxx[k]) : 0;
        const double ry = a.ppy[k] > 0 && a.myy[k] > 0 ? fabs(a.pym[k]) / sqrt(a.ppy[k] * a.myy[k]) : 0;
        if (rx + ry > top + 1e-9) { top = rx + ry; best = k; }
    }
    return best;
}

void LogWindow(double secs)
{
    if (g_cfg.dlssPoseMotion && g_cfg.dlssPosePick && g_pickWith + g_pickNoFeed + g_pickNoMatch)
        LOGI("pose pick: %u DLSS evaluations in %.1f s given candidate frames; the flow for %u without a pose feed, %u without a time "
             "match; frame offset %d%s (the GPU's choices are in the dlss stats)", g_pickWith, secs, g_pickNoFeed, g_pickNoMatch,
             g_cfg.dlssPoseFrames >= 0 ? g_cfg.dlssPoseFrames : g_autoFrames == -99 ? 2 : g_autoFrames,
             g_cfg.dlssPoseFrames >= 0 ? "" : g_autoFrames == -99 ? " (auto, none measured yet)" : " (auto)");
    g_pickWith = g_pickNoFeed = g_pickNoMatch = 0;
    const uint32_t mAll = g_mUsed + g_mNoFeed + g_mLate + g_mAhead + g_mFirst + g_mSame + g_mNoOffset;
    if (g_cfg.dlssPoseMotion && mAll)
        LOGI("pose motion: %u of %u DLSS evaluations in %.1f s with the head rotation; the flow for %u (no pose feed %u, not a first draw %u, "
             "frame not published yet %u, a history's first frame %u, the same frame again %u, no alignment measured yet %u); frame "
             "offset %d%s, match on %s", g_mUsed, mAll, secs, mAll - g_mUsed, g_mNoFeed, g_mLate, g_mAhead, g_mFirst, g_mSame, g_mNoOffset,
             g_cfg.dlssPoseFrames >= 0 ? g_cfg.dlssPoseFrames : g_autoFrames, g_cfg.dlssPoseFrames >= 0 ? "" : " (auto)",
             g_cfg.dlssPoseVsync ? "vsync" : "submit time");
    uint32_t stepAll = 0;
    for (uint32_t v : g_mStepHist) stepAll += v;
    if (stepAll) {
        char h[160];
        int o = 0;
        for (int k = 0; k < kStepBins; ++k)
            o += snprintf(h + o, sizeof(h) - o, "%s%s%+d %u", k ? ", " : "", k == 0 ? "<=" : k == kStepBins - 1 ? ">=" : "", k + kStepMin,
                          g_mStepHist[k]);
        LOGI("pose motion: the time match's frame step between a history's frames: [%s] (1: the next frame; 0 and 2 together: the "
             "match flipping); frame tracking %s, %u corrections", h, g_cfg.dlssPoseTrack ? "on" : "off", g_trackResyncs);
        g_trackResyncs = 0;
    }
    memset(g_mStepHist, 0, sizeof(g_mStepHist));
    uint32_t phaseAll = 0;
    for (uint32_t v : g_mPhaseHist) phaseAll += v;
    if (phaseAll) {
        char h[160];
        int o = 0;
        for (int k = 0; k < 10; ++k) o += snprintf(h + o, sizeof(h) - o, "%s%u", k ? " " : "", g_mPhaseHist[k]);
        LOGI("pose motion: first draws between vsyncs, in tenths of a period from the listed vsync: [%s] (matched %.2f period later)", h,
             g_cfg.dlssPosePhase);
    }
    memset(g_mPhaseHist, 0, sizeof(g_mPhaseHist));
    g_mNoOffset = 0;
    uint32_t aheadAll = 0;
    for (uint32_t v : g_mAheadHist) aheadAll += v;
    if (aheadAll) {
        char h[160];
        int o = 0;
        for (int k = 0; k < kAheadBins; ++k)
            o += snprintf(h + o, sizeof(h) - o, "%s%s%+d %u", k ? ", " : "", k == 0 ? "<=" : k == kAheadBins - 1 ? ">=" : "",
                          k + kAheadMin, g_mAheadHist[k]);
        LOGI("pose motion: at first draws, the frame shown vs the newest pose published, in frames: [%s] (> 0: not published yet)", h);
    }
    memset(g_mAheadHist, 0, sizeof(g_mAheadHist));
    g_mUsed = g_mNoFeed = g_mLate = g_mAhead = g_mFirst = g_mSame = 0;
    for (int side = 0; side < 2; ++side) {
        Acc &a = g_acc[side];
        if (!a.n) {
            if (a.unmatched || a.noPrev) LOGI("pose: eye %d: %u new frames without a pose (%u first of a stream)", side, a.unmatched, a.noPrev);
            a = Acc{};
            continue;
        }
        const int best = Best(a);
        char med[160];
        int o = 0;
        for (int k = 0; k < kOffsets; ++k) {
            std::sort(a.res[k].begin(), a.res[k].end());
            o += snprintf(med + o, sizeof(med) - o, "%s%+d %.3f", k ? ", " : "", k - kMid,
                          a.res[k].empty() ? -1.0f : a.res[k][a.res[k].size() / 2]);
        }
        std::sort(a.meas.begin(), a.meas.end());
        std::sort(a.pred.begin(), a.pred.end());
        const float m50 = a.meas[a.meas.size() / 2], p50 = a.pred[a.pred.size() / 2];
        const std::vector<float> &rb = a.res[best];
        const size_t under = std::lower_bound(rb.begin(), rb.end(), 0.1f) - rb.begin();
        const double nb = std::max(a.in[best], 1u);
        LOGI("pose: eye %d, %u frames in %.1f s (%u without a pose): median residual px by frame offset [%s]; aligned at %+d: median %.3f, "
             "%.0f%% under 0.1 px, %u outliers (shift over %.0f px or residual over %.0f px); inliers rms x %.3f y %.3f px, slope "
             "(measured / predicted) x %.3f y %.3f; |shift| p50 measured %.3f predicted %.3f px",
             side, a.n, secs, a.unmatched + a.noPrev, med, best - kMid, rb.empty() ? -1.0f : rb[rb.size() / 2],
             rb.empty() ? 0.0 : 100.0 * under / a.n, a.out[best], kClip, kOutlier, sqrt(a.ex2[best] / nb), sqrt(a.ey2[best] / nb),
             a.ppx[best] > 0 ? a.pxm[best] / a.ppx[best] : 0.0, a.ppy[best] > 0 ? a.pym[best] / a.ppy[best] : 0.0, m50, p50);
        a = Acc{};
    }
}

} // namespace

// (test hook) the latest summary, per eye: frames, best offset, the inliers' rms x, rms y, slope x, slope y
static float g_lastSummary[2][6];

void PoseProbeMeasure(int streamId, int slice, int side, UINT w, UINT h, LONGLONG qpc, const float *model)
{
    // Optional trace receiver opens a separate mapping. Never touch game memory or render state.
    static HANDLE traceMap = nullptr;
    static MotionTraceShared* trace = nullptr;
    static DWORD traceTry = 0;
    if (!trace && GetTickCount()-traceTry >= 1000) {
        traceTry = GetTickCount();
        traceMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, VU_MOTION_TRACE_NAME);
        if (traceMap) {
            trace = (MotionTraceShared*)MapViewOfFile(traceMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(MotionTraceShared));
            if (!trace) { CloseHandle(traceMap); traceMap = nullptr; }
        }
    }
    if (trace) {
        LARGE_INTEGER received; QueryPerformanceCounter(&received);
        MotionTracePublish(trace, streamId, slice, side, w, h,
            double(qpc)/double(g_qpf.QuadPart), double(received.QuadPart)/double(g_qpf.QuadPart), model);
    }
    if (!g_ps || side < 0 || side > 1 || model[6] <= 4.0f) return;   // (weight: too little structure for a fit)
    if (g_pending.size() >= 256) return;
    // the fit at the picture's centre is a0 (x), a3 (y)
    g_pending.push_back({ side, w, h, double(qpc) / double(g_qpf.QuadPart), model[0], model[3], model[6] });
    g_pendingKey.push_back(streamId * 2 + slice);
}

void PoseProbeTick(LONGLONG now)
{
    if (!Open(now)) {
        g_pending.clear();
        g_pendingKey.clear();
        return;
    }
    const double nowSec = double(now) / double(g_qpf.QuadPart);
    size_t keep = 0;
    for (size_t i = 0; i < g_pending.size(); ++i) {
        const Pending &p = g_pending[i];
        if (nowSec - p.drawSec < kWaitSec) {   // (later frames' poses are needed for k > 0)
            g_pending[keep] = p;
            g_pendingKey[keep++] = g_pendingKey[i];
            continue;
        }
        Acc &a = g_acc[p.side];
        StreamState &s = State(g_pendingKey[i]);
        uint32_t index = 0, newest = 0;
        if (!LatestBefore(p.drawSec, index, newest)) {
            a.unmatched++;
            s.havePrev = false;
            s.track.have = false;
            continue;
        }
        if (!s.havePrev) s.track.have = false;
        index = TrackNext(s.track, index);
        if (!s.havePrev || index <= s.prevIndex) {
            if (index <= s.prevIndex && s.havePrev) a.unmatched++;
            else a.noPrev++;
            s.prevIndex = index;
            s.havePrev = true;
            continue;
        }
        float pdx[kOffsets] = {}, pdy[kOffsets] = {};
        bool ok[kOffsets] = {};
        for (int k = 0; k < kOffsets; ++k) {
            VuPoseEntry c, q;
            const uint32_t ci = index + k - kMid, qi = s.prevIndex + k - kMid;
            ok[k] = ReadEntry(ci, c) && ReadEntry(qi, q) && Predict(c, q, p.side, p.w, p.h, pdx[k], pdy[k]);
        }
        s.prevIndex = index;
        if (!ok[kMid]) {
            a.unmatched++;
            continue;
        }
        a.n++;
        const bool measIn = fabsf(p.mx) < kClip && fabsf(p.my) < kClip;
        for (int k = 0; k < kOffsets; ++k) {
            if (!ok[k] || !measIn || !(fabsf(pdx[k]) < kClip && fabsf(pdy[k]) < kClip)) {
                a.out[k]++;
                continue;
            }
            const float ex = p.mx - pdx[k], ey = p.my - pdy[k], e = sqrtf(ex * ex + ey * ey);
            a.res[k].push_back(e);
            if (e > kOutlier) {
                a.out[k]++;
                continue;
            }
            a.in[k]++;
            a.ex2[k] += ex * ex;
            a.ey2[k] += ey * ey;
            a.pxm[k] += pdx[k] * p.mx;
            a.ppx[k] += pdx[k] * pdx[k];
            a.pym[k] += pdy[k] * p.my;
            a.ppy[k] += pdy[k] * pdy[k];
            a.mxx[k] += p.mx * p.mx;
            a.myy[k] += p.my * p.my;
        }
        a.meas.push_back(sqrtf(p.mx * p.mx + p.my * p.my));
        a.pred.push_back(sqrtf(pdx[kMid] * pdx[kMid] + pdy[kMid] * pdy[kMid]));
        if (g_frameLines < kFrameLines) {
            ++g_frameLines;
            char pr[320];
            int o = 0;
            for (int k = 0; k < kOffsets; ++k)
                o += snprintf(pr + o, sizeof(pr) - o, "%sk=%+d %+.3f %+.3f", k ? ", " : "", k - kMid, pdx[k], pdy[k]);
            LOGI("pose: frame %u (eye %d, stream key %d): measured %+.3f %+.3f px, predicted %s (weight %.0f)", index, p.side,
                 g_pendingKey[i], p.mx, p.my, pr, p.weight);
        }
    }
    g_pending.resize(keep);
    g_pendingKey.resize(keep);
    if (!g_windowStart) g_windowStart = now;
    const double secs = double(now - g_windowStart) / double(g_qpf.QuadPart);
    if (secs >= 2.0) {
        for (int side = 0; side < 2; ++side) {
            const Acc &a = g_acc[side];
            if (!a.n) continue;
            const int best = Best(a);
            g_lastSummary[side][0] = (float)a.n;
            g_lastSummary[side][1] = (float)(best - kMid);
            const double nb = std::max(a.in[best], 1u);
            g_lastSummary[side][2] = (float)sqrt(a.ex2[best] / nb);
            g_lastSummary[side][3] = (float)sqrt(a.ey2[best] / nb);
            g_lastSummary[side][4] = a.ppx[best] > 0 ? (float)(a.pxm[best] / a.ppx[best]) : 0.0f;
            g_lastSummary[side][5] = a.ppy[best] > 0 ? (float)(a.pym[best] / a.ppy[best]) : 0.0f;
        }
        {   // poseFrames=auto: both eyes agree, enough frames, a small median residual
            int k0 = -99;
            bool agree = true;
            for (int side = 0; side < 2 && agree; ++side) {
                Acc &a = g_acc[side];
                const int best = Best(a);
                std::vector<float> r = a.res[best];
                std::sort(r.begin(), r.end());
                const bool good = a.n >= 60 && !r.empty() && r[r.size() / 2] < 0.5f;
                if (!good) agree = false;
                else if (k0 == -99) k0 = best - kMid;
                else if (k0 != best - kMid) agree = false;
            }
            if (agree && k0 != -99 && k0 != g_autoFrames) {
                LOGI("pose motion: the probe's frame offset is %+d (was %d; -99: none)", k0, g_autoFrames);
                g_autoFrames = k0;
            }
        }
        LogWindow(secs);
        g_windowStart = now;
    }
}

bool PoseMotion(uint64_t key, int side, UINT w, UINT h, LONGLONG qpc, bool firstDraw, float H[9])
{
    MotionState &m = Motion(key);
    auto Flow = [&](uint32_t &why, int k) {
        ++why;
        ++g_mTotals[k];
        return false;
    };
    if (!g_ps || side < 0 || side > 1) { m.have = m.track.have = false; return Flow(g_mNoFeed, 1); }
    if (!firstDraw) { m.have = m.track.have = false; return Flow(g_mLate, 2); }
    uint32_t index = 0, newest = 0;
    const int frames = g_cfg.dlssPoseFrames >= 0 ? g_cfg.dlssPoseFrames : g_autoFrames;
    if (frames == -99) { m.have = m.track.have = false; ++g_mNoOffset; ++g_mTotals[1]; return false; }
    if (!LatestBefore(double(qpc) / double(g_qpf.QuadPart), index, newest)) { m.have = m.track.have = false; return Flow(g_mNoFeed, 1); }
    if (g_lastPhase >= 0) g_mPhaseHist[std::min(9, (int)(g_lastPhase * 10))]++;
    index = (uint32_t)((int64_t)index + frames);
    if (m.have && m.track.have) {   // (the time match's own step, before tracking)
        const int step = std::max(kStepMin, std::min(kStepMin + kStepBins - 1, (int)((int64_t)index - (int64_t)m.track.raw)));
        g_mStepHist[step - kStepMin]++;
    }
    if (!m.have) m.track.have = false;
    index = TrackNext(m.track, index);
    {
        const int ahead = std::max(kAheadMin, std::min(kAheadMin + kAheadBins - 1, (int)((int64_t)index - (int64_t)newest)));
        g_mAheadHist[ahead - kAheadMin]++;
    }
    VuPoseEntry cur;
    if (index > newest || !ReadEntry(index, cur)) { m.have = m.track.have = false; return Flow(g_mAhead, 3); }
    if (!m.have || index < m.index) {
        m.have = true;
        m.index = index;
        m.pose = cur;
        return Flow(g_mFirst, 4);
    }
    if (index == m.index) return Flow(g_mSame, 5);
    // R = Rprev^T Rcur (eye to tracking space each); in tangent space (x right, y down, z forward)
    // that is S R S with S = diag(1, -1, -1); H = K S R S K^-1, K: tangents -> input pixels
    const float *pr = g_ps->eyeProj[side];
    const double l = pr[0], r = pr[1], t = pr[2], b = pr[3];
    if (!(r > l) || !(b > t)) { m.have = m.track.have = false; return Flow(g_mNoFeed, 1); }
    const float(*E)[4] = g_ps->eyeToHead[side];
    double Rc[3][3], Rp[3][3], R[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            Rc[i][j] = Rp[i][j] = 0;
            for (int k = 0; k < 3; ++k) {
                Rc[i][j] += cur.pose[i][k] * E[k][j];
                Rp[i][j] += m.pose.pose[i][k] * E[k][j];
            }
        }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) R[i][j] = Rp[0][i] * Rc[0][j] + Rp[1][i] * Rc[1][j] + Rp[2][i] * Rc[2][j];
    const double sg[3] = { 1, -1, -1 };
    const double kx = w / (r - l), ky = h / (b - t);
    const double K[3][3] = { { kx, 0, -l * kx }, { 0, ky, -t * ky }, { 0, 0, 1 } };
    const double Ki[3][3] = { { 1 / kx, 0, l }, { 0, 1 / ky, t }, { 0, 0, 1 } };
    double A[3][3], Hd[3][3];
    for (int i = 0; i < 3; ++i)   // A = (S R S) Ki
        for (int j = 0; j < 3; ++j) {
            A[i][j] = 0;
            for (int k = 0; k < 3; ++k) A[i][j] += sg[i] * R[i][k] * sg[k] * Ki[k][j];
        }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) Hd[i][j] = K[i][0] * A[0][j] + K[i][1] * A[1][j] + K[i][2] * A[2][j];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) H[i * 3 + j] = (float)(Hd[i][j] / Hd[2][2]);
    m.index = index;
    m.pose = cur;
    ++g_mUsed;
    ++g_mTotals[0];
    return true;
}

bool PoseCandidates(int side, LONGLONG qpc, VbDlssDesc &d)
{
    if (!g_ps || side < 0 || side > 1) { ++g_pickNoFeed; return false; }
    uint32_t index = 0, newest = 0;
    if (!LatestBefore(double(qpc) / double(g_qpf.QuadPart), index, newest)) { ++g_pickNoMatch; return false; }
    // (the window is wide enough that the offset need not be measured first: +2 in the headset)
    const int frames = g_cfg.dlssPoseFrames >= 0 ? g_cfg.dlssPoseFrames : g_autoFrames == -99 ? 2 : g_autoFrames;
    const uint32_t expect = (uint32_t)((int64_t)index + frames);
    d.poseBase = expect - 3;
    d.poseExpect = expect;
    d.poseMask = 0;
    const float(*E)[4] = g_ps->eyeToHead[side];
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t k = d.poseBase + i;
        VuPoseEntry e;
        if ((int32_t)(k - newest) > 0 || !ReadEntry(k, e)) continue;
        for (int r = 0; r < 3; ++r)   // eye to tracking space
            for (int c = 0; c < 3; ++c)
                d.poseRot[i][r * 3 + c] = e.pose[r][0] * E[0][c] + e.pose[r][1] * E[1][c] + e.pose[r][2] * E[2][c];
        d.poseMask |= 1u << i;
    }
    if (!d.poseMask) { ++g_pickNoMatch; return false; }
    for (int k = 0; k < 4; ++k) d.poseProj[k] = g_ps->eyeProj[side][k];
    d.poseMaxErr = g_cfg.dlssPoseMaxErr;
    ++g_pickWith;
    return true;
}

} // namespace vu

// Test hook: PoseMotion's evaluations since the last reset (6 words: with the pose, then with the
// flow because no feed, not a first draw, not published yet, a history's first frame, the same frame).
extern "C" __declspec(dllexport) int VrUpscaleDebugPoseMotion(uint32_t *out, int reset)
{
    memcpy(out, vu::g_mTotals, sizeof(vu::g_mTotals));
    if (reset) memset(vu::g_mTotals, 0, sizeof(vu::g_mTotals));
    return 0;
}

// Test hook: the latest pose summary per eye (12 floats: eye 0 then eye 1, each frames, best frame
// offset, the inliers' rms x, rms y, slope x, slope y); reset = 1 clears it.
extern "C" __declspec(dllexport) int VrUpscaleDebugPose(float *out, int reset)
{
    memcpy(out, vu::g_lastSummary, sizeof(vu::g_lastSummary));
    if (reset) memset(vu::g_lastSummary, 0, sizeof(vu::g_lastSummary));
    return 0;
}
