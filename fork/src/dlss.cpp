// (fork) DLSS SR stage: loads dlss_bridge.dll (MSVC, built by the parent repo: src/dlss_bridge.cpp)
// and hands it one eye per evaluation from temporal.cpp's RunStream. Render thread only, under
// g_workLock, except where noted. NGX initializes on the render thread the frame after DLSS is
// first wanted (about 1 s, once per process: it cannot run on another thread with the compositor's
// device). Until then, or after a failure, streams run vrupscale's own temporal accumulation.
#include "internal.h"
#include "../../src/dlss_bridge.h"

#include <vector>

namespace vu {

namespace {
PFN_vb_start g_start;
PFN_vb_status g_status;
PFN_vb_eval g_eval;
PFN_vb_release g_release;
PFN_vb_stats g_statsFn;
bool g_loadTried = false, g_loaded = false;
ID3D11Device *g_device = nullptr;   // the device NGX was started on (one compositor device)
int g_state = 0;                    // 1 ready, 0 not started / started, -1 failed for good
int g_failures = 0;
std::vector<uint64_t> g_releaseQueue;
SRWLOCK g_queueLock = SRWLOCK_INIT;

bool Load()
{
    if (g_loadTried) return g_loaded;
    g_loadTried = true;
    const std::wstring path = g_dllDir + L"\\dlssflow3_bridge.dll";
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        LOGE("dlss: cannot load %ls (error %lu); Original view preserved without DLSS", path.c_str(), GetLastError());
        return false;
    }
    g_start = (PFN_vb_start)GetProcAddress(m, "vb_start");
    g_status = (PFN_vb_status)GetProcAddress(m, "vb_status");
    g_eval = (PFN_vb_eval)GetProcAddress(m, "d2_eval");
    g_release = (PFN_vb_release)GetProcAddress(m, "d2_release");
    g_statsFn = (PFN_vb_stats)GetProcAddress(m, "vb_stats");
    if (!g_start || !g_status || !g_eval || !g_release || !g_statsFn) {
        LOGE("dlss: %ls is not a matching bridge", path.c_str());
        return false;
    }
    g_loaded = true;
    LOGI("dlss: bridge loaded from %ls", path.c_str());
    return true;
}

std::wstring DefaultCache()
{
    wchar_t b[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
    return (n > 0 && n < MAX_PATH) ? std::wstring(b, n) + L"\\DLSSFLOW3\\ngx" : g_dllDir + L"\\ngx";
}
}

// Is DLSS ready to replace the accumulation on this device? Starts NGX the first time.
bool DlssReady(ID3D11Device *dev)
{
    if (!DlssMode(g_cfg) || g_state < 0) return false;
    if (g_state == 1) return dev == g_device;
    if (!g_device) {
        if (!Load()) { g_state = -1; return false; }
        std::wstring rt = g_cfg.dlssRuntime.empty() ? g_dllDir : g_cfg.dlssRuntime;
        {   // the self-test points at the parent repo's build
            wchar_t b[MAX_PATH * 2];
            DWORD n = GetEnvironmentVariableW(L"VRUPSCALE_DLSS_RUNTIME", b, MAX_PATH * 2);
            if (n > 0 && n < MAX_PATH * 2) rt.assign(b, n);
        }
        const std::wstring cache = g_cfg.dlssCache.empty() ? DefaultCache() : g_cfg.dlssCache;
        char msg[256] = "";
        if (g_start(dev, rt.c_str(), cache.c_str(), msg, sizeof(msg)) != 0) {
            LOGE("dlss: could not start (%s); Original view preserved without DLSS", msg);
            g_state = -1;
            return false;
        }
        g_device = dev;
        LOGI("dlss: starting (runtime %ls, cache %ls); NGX initializes on the next frame", rt.c_str(), cache.c_str());
        return false;
    }
    if (dev != g_device) return false;
    char msg[256] = "";
    const int st = g_status(dev, msg, sizeof(msg));
    if (st == 1) {
        g_state = 1;
        LOGI("dlss: ready (%s)", msg);
    } else if (st < 0) {
        g_state = -1;
        LOGE("dlss: NGX failed (%s); Original view preserved without DLSS", msg);
    }
    return g_state == 1;
}

// One eye of one stream. Returns false if DLSS failed (the caller falls back for this run on).
bool DlssEvaluate(VbDlssDesc &d)
{
    if (!Load()) return false;
    if (!g_device) g_device = d.device;
    {   // histories whose streams went away (queued from any thread)
        AcquireSRWLockExclusive(&g_queueLock);
        std::vector<uint64_t> q;
        q.swap(g_releaseQueue);
        ReleaseSRWLockExclusive(&g_queueLock);
        for (uint64_t k : q) g_release(g_device, k);
    }
    d.size = sizeof(VbDlssDesc);
    d.device = g_device;
    char msg[256] = "";
    const int rc = g_eval(&d, msg, sizeof(msg));
    if (rc < 0) {
        LOGE("dlss: evaluation failed for history %llx (%s)", (unsigned long long)d.key, msg);
        if (++g_failures >= 3) {
            g_state = -1;
            LOGE("dlss: %d failures; turned off until restart, Original view preserved without DLSS", g_failures);
        }
        return false;
    }
    if (rc == 1) LOGI("dlss: history %llx %s", (unsigned long long)d.key, msg);
    return true;   // (2: nothing to hold yet, the proxy keeps what it has)
}

void DlssForget(uint64_t key)
{
    if (!g_loaded) return;
    AcquireSRWLockExclusive(&g_queueLock);
    g_releaseQueue.push_back(key);
    ReleaseSRWLockExclusive(&g_queueLock);
}

void DlssLogStats(ID3D11Device *dev, double seconds)
{
    if (g_state != 1 || dev != g_device) return;
    VbStats s = {};
    if (g_statsFn(dev, &s, 0) != 0) return;
    const double n = s.evals > 0 ? s.evals : 1, g = s.gpuSamples > 0 ? s.gpuSamples : 1;
    LOGI("stats:   dlss: %d cumulative evaluations (interval %.1f s), %d histories, %d created (%.0f ms), %d resets, %d failures; render-thread CPU "
         "%.3f ms avg %.3f max; GPU (%d sampled) prepare %.3f + DLSS %.3f + store %.3f ms",
         s.evals, seconds, s.slots, s.created, s.createMs, s.resets, s.failures, s.cpuMs / n,
         s.cpuMaxMs, s.gpuSamples, s.gpuPrepareMs / g, s.gpuDlssMs / g, s.gpuStoreMs / g);
    const int picks = s.poseUsed + s.poseFlowErr + s.poseFlowWeak + s.poseFlowNone;
    if (picks > 0)
        LOGI("stats:   dlss pose pick: %d new frames, %d with the head rotation (mean fit error %.3f px), the flow for %d (no candidate "
             "fits) + %d (too little structure) + %d (no history or candidate); chosen frame vs the time match -3..+4: [%d %d %d %d %d "
             "%d %d %d]", picks, s.poseUsed, s.poseUsed ? s.poseErrSum / s.poseUsed : 0.0, s.poseFlowErr, s.poseFlowWeak, s.poseFlowNone,
             s.posePick[0], s.posePick[1], s.posePick[2], s.posePick[3], s.posePick[4], s.posePick[5], s.posePick[6], s.posePick[7]);
}

int DlssDebugStats(VbStats *out, int reset)
{
    if (!g_loaded || !g_device) return -1;
    return g_statsFn(g_device, out, reset);
}

}

// Self-test hook: DLSS totals since the last reset (-1: DLSS not started).
extern "C" __declspec(dllexport) int VrUpscaleDebugDlss(VbStats *out, int reset)
{
    return vu::DlssDebugStats(out, reset);
}
