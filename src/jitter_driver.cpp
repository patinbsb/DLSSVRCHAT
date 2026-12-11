// Pose jitter: a SteamVR driver without devices that adds a known sub-pixel rotation to the HMD pose before any client
// sees it, so VRChat's own eye render (the DLSS input) carries a jitter. Nothing is loaded into VRChat. It hooks
// IVRServerDriverHost::TrackedDevicePoseUpdated (vtable slot 1) in vrserver, as Space Calibrator does, and changes only
// device 0 (the HMD) and only while jitter.ini enables it.
//
// Slots: one jitter value per DISPLAY period. The headset ran at 144 Hz with VRChat at 72, 48 or 36 fps; Install now
// sets 80 Hz (VRChat at 80, 40 or 26.7 fps). The display period comes from the HMD's property either way, so the
// compositor reads a display pose at every display tick, also between VRChat's frames. The tick phase comes from the
// bridge, which stamps its first eye draw of every compositor tick into shared memory (jitter_shared.h); the slot
// boundary is boundaryPermille of a display period after it. The schedule is steered toward the measured phase a
// little at every tick (jitter_core.h steer); it is re-anchored only when it stays more than a quarter slot off.
// Without bridge ticks the schedule runs free at the display period (the bridge's un-jitter needs the ticks anyway).
// Safety: with requireBridge=1 (default) a pose is jittered only while the bridge reports that it removes the jitter
// from the displayed picture, and never after the owner process has gone.
//
// jitter.ini (section [jitter], in %LOCALAPPDATA%\DLSSFLOW3, or D2J_FOLDER), read once a second:
//   enabled=0|1       apply jitter (default 0: the driver only passes poses through)
//   pattern=0|1|2     0 Halton(2,3) 16 phases, 1 four corners, 2 Halton(5,7) (default: keeps its
//                     coverage when VRChat renders every 1st to 4th slot)
//   pixelMilliDeg=146 angular size of one picture pixel at the image centre (146 = 2x step)
//   boundaryPermille=400  slot boundary after the bridge's tick stamp, in thousandths of a display
//                     period (VRChat's pose read is about 1.4 ms before the stamp at 144 Hz; 400 puts
//                     both about 2.8 ms from a boundary; at 80 Hz the boundary is 5 ms after the stamp and the
//                     read about 6 ms from either boundary, checked by the driver test at D2_DISPLAY_HZ=80)
//   requireBridge=1   jitter only while the bridge removes it from the display (0: always, the launcher's
//                     shimmer step and tests)
//   owner=0           process id of the launcher; jitter stops when that process has gone
//
// Time: every time the driver uses is QpcSeconds(). An offline test (tests/jitter_driver_test.cpp, with its own
// shared-memory name in D2J_SHARED_NAME) drives it with d2j_test_clock, so the timing checks do not depend on how
// fast the test machine runs.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

#include "openvr_driver.h"
#include "MinHook.h"
#include "jitter_core.h"
#include "jitter_shared.h"

namespace {

constexpr const char *kRevision = "dlssflow3-1";

std::atomic<uint64_t> g_testClock{0};   // a test's virtual time (double bits); 0: the real QPC clock

double QpcSeconds()
{
    const uint64_t v = g_testClock.load(std::memory_order_relaxed);
    if (v) { double t; memcpy(&t, &v, 8); return t; }
    static const double inv = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / double(f.QuadPart); }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * inv;
}

std::wstring Folder()
{
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"D2J_FOLDER", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return buf;
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, buf))) return L".";
    std::wstring d = std::wstring(buf) + L"\\DLSSVRCHAT";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

struct Config {
    bool enabled = false, requireBridge = true;
    int pattern = d2j::kHalton57;
    double pixelRad = 0.146 * 3.14159265358979323846 / 180;
    double boundary = 0.4;
    uint32_t owner = 0;
    bool operator!=(const Config &o) const
    {
        return enabled != o.enabled || pattern != o.pattern || pixelRad != o.pixelRad || requireBridge != o.requireBridge || boundary != o.boundary || owner != o.owner;
    }
};

SRWLOCK g_lock = SRWLOCK_INIT;
Config g_cfg;                       // under g_lock
d2j::Schedule g_sched;              // under g_lock

HANDLE g_sharedMap = nullptr;
D2JShared *g_shared = nullptr;       // null when the mapping cannot be opened: then requireBridge keeps jitter off

std::atomic<uint64_t> g_updates{0}, g_applied{0};
std::atomic<int> g_gateOpen{0};      // the last HMD update found the bridge ready (diagnostic)
std::atomic<int64_t> g_lastSlot{0};
std::atomic<uint64_t> g_lastQx{0}, g_lastQy{0};   // last applied pattern offset (double bits)

using PoseUpdatedFn = void (*)(vr::IVRServerDriverHost *, uint32_t, const vr::DriverPose_t &, uint32_t);
PoseUpdatedFn g_orig[2] = {};
void *g_targets[2] = {};
int g_hooks = 0;

std::wstring g_folder;
std::string g_logText;
bool g_logging = false;

void Log(const char *fmt, ...)
{
    if (!g_logging) return;
    char line[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    g_logText += line;
    g_logText += "\n";
}

void Append(const std::wstring &name, std::string &text)
{
    if (!g_logging) {
        text.clear();
        return;
    }
    if (text.empty()) return;
    FILE *f = _wfopen((g_folder + L"\\" + name).c_str(), L"ab");
    if (f) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
    text.clear();
}

template <int N>
void PoseDetour(vr::IVRServerDriverHost *self, uint32_t which, const vr::DriverPose_t &pose, uint32_t size)
{
    g_updates.fetch_add(1, std::memory_order_relaxed);
    alignas(16) unsigned char buf[1024];
    if (which == vr::k_unTrackedDeviceIndex_Hmd && size >= sizeof(vr::DriverPose_t) && size <= sizeof buf) {
        Config c;
        d2j::Schedule s;
        AcquireSRWLockShared(&g_lock);
        c = g_cfg;
        s = g_sched;
        ReleaseSRWLockShared(&g_lock);
        const double now = QpcSeconds();
        // The bridge renews readyUntilQpc at every eye draw it can remove the jitter from. A bridge
        // that stops (mode Original, no avatar data, compositor gone) closes the gate within 250 ms.
        const bool gate = !c.requireBridge || (g_shared && now < g_shared->bridge.readyUntilQpc);
        g_gateOpen.store(gate ? 1 : 0, std::memory_order_relaxed);
        if (g_shared) g_shared->hook.updates = g_updates.load(std::memory_order_relaxed);
        if (!(c.enabled && gate) && g_shared) g_shared->hook.passQpc = now;
        if (c.enabled && gate) {
            const int64_t slot = d2j::slotAt(s, now);
            // VRChat and the compositor can sample the same slot on either side of a
            // calibration update. Both poses must carry the same rotation.
            D2JAngles angles{};
            int64_t previousSlot = 0;
            if (!g_shared || !d2jReadApplied(g_shared, angles, &previousSlot) || previousSlot != slot)
                angles = d2jPictureAngles(g_shared, now, c.pixelRad);
            double px, py;
            d2j::patternOffset(c.pattern, slot, px, py);
            const d2j::Quat j = d2j::fromRotationVector(py * angles.y, px * angles.x, 0);
            memcpy(buf, &pose, size);
            auto *p = reinterpret_cast<vr::DriverPose_t *>(buf);
            const d2j::Quat h{p->qDriverFromHeadRotation.w, p->qDriverFromHeadRotation.x, p->qDriverFromHeadRotation.y, p->qDriverFromHeadRotation.z};
            const d2j::Quat r = d2j::mul(h, j);
            p->qDriverFromHeadRotation = {r.w, r.x, r.y, r.z};
            g_applied.fetch_add(1, std::memory_order_relaxed);
            g_lastSlot.store(slot, std::memory_order_relaxed);
            uint64_t bx, by;
            memcpy(&bx, &px, 8);
            memcpy(&by, &py, 8);
            g_lastQx.store(bx, std::memory_order_relaxed);
            g_lastQy.store(by, std::memory_order_relaxed);
            if (g_shared) {
                g_shared->hook.applied = g_applied.load(std::memory_order_relaxed);
                d2jWriteApplied(g_shared, slot, angles, now);
            }
            g_orig[N](self, which, *p, size);
            return;
        }
    }
    g_orig[N](self, which, pose, size);
}

const PoseUpdatedFn kDetours[2] = {&PoseDetour<0>, &PoseDetour<1>};

class Provider : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext *ctx) override
    {
        g_folder = Folder();
        Log("[%s] init pid %lu", kRevision, GetCurrentProcessId());
        m_host = static_cast<vr::IVRServerDriverHost *>(ctx->GetGenericInterface(vr::IVRServerDriverHost_Version));
        void *host005 = ctx->GetGenericInterface("IVRServerDriverHost_005");
        m_props = static_cast<vr::IVRProperties *>(ctx->GetGenericInterface(vr::IVRProperties_Version));
        g_shared = d2jOpen(g_sharedMap);
        Log("shared memory %s; properties %s", g_shared ? "open" : "UNAVAILABLE (requireBridge keeps jitter off)", m_props ? "available" : "unavailable");
        if (MH_Initialize() != MH_OK) {
            Log("MinHook init failed; poses pass through");
        } else {
            for (void *h : {static_cast<void *>(m_host), host005}) {
                if (!h || g_hooks >= 2) continue;
                void *target = (*static_cast<void ***>(h))[1];
                if (target == g_targets[0]) continue;
                const int n = g_hooks;
                MH_STATUS st = MH_CreateHook(target, reinterpret_cast<void *>(kDetours[n]), reinterpret_cast<void **>(&g_orig[n]));
                if (st == MH_OK) st = MH_EnableHook(target);
                Log("hook %s TrackedDevicePoseUpdated at %p: %s", h == m_host ? "006" : "005", target, MH_StatusToString(st));
                if (st == MH_OK) g_targets[g_hooks++] = target;
            }
        }
        ReadConfig(true);
        Append(L"jitter-driver.log", g_logText);
        return vr::VRInitError_None;   // a driver that cannot hook stays inert, never fails SteamVR
    }

    void Cleanup() override
    {
        if (g_hooks) MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_hooks = 0;
        Log("cleanup: %llu pose updates, %llu jittered", (unsigned long long)g_updates.load(), (unsigned long long)g_applied.load());
        Append(L"jitter-driver.log", g_logText);
        if (g_shared) {
            D2JDriverBlock b{};   // (a bridge must not take this driver for alive afterwards)
            d2jWriteDriver(g_shared, b);
            d2jClose(g_sharedMap, g_shared);
        }
    }

    double DisplayPeriodNow() const { return DisplayPeriod(); }
    int PhaseSource() const { return m_phaseSource; }
    uint64_t Anchors() const { return m_anchors; }
    const char *const *GetInterfaceVersions() override { return vr::k_InterfaceVersions; }
    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}

    void RunFrame() override
    {
        const double now = QpcSeconds();
        // Step 10: the launcher turns the jitter off while the SteamVR dashboard is open, so jitter.ini is also checked every
        // 0.1 s for a new write time (one attribute query) and read at once when it changed; the full read stays once a second.
        bool changed = false;
        if (now - m_stampAt >= .1) {
            m_stampAt = now;
            WIN32_FILE_ATTRIBUTE_DATA attributes{};
            if (GetFileAttributesExW((g_folder + L"\\jitter.ini").c_str(), GetFileExInfoStandard, &attributes)) {
                const uint64_t stamp = (uint64_t(attributes.ftLastWriteTime.dwHighDateTime) << 32) | attributes.ftLastWriteTime.dwLowDateTime;
                changed = m_stamp && stamp != m_stamp;
                m_stamp = stamp;
            }
        }
        if (changed) ReadConfig(false);
        if (now - m_configAt >= 1.0) {
            m_configAt = now;
            ReadDisplay(now);
            ReadConfig(false);
            Append(L"jitter-driver.log", g_logText);
        }
        // The bridge's tick stamp: the phase of the compositor's ticks in QPC time, no clock needed.
        double tick = 0;
        bool beat = false;
        if (g_shared) {
            tick = g_shared->bridge.tickQpc;
            beat = tick > 0 && now >= tick && now - tick < 0.1;
        }
        const double display = DisplayPeriod();
        if (beat && tick != m_lastTick) {
            m_lastTick = tick;
            Follow(tick + m_cfg.boundary * display, display, now);
        }
        if (!beat && m_phaseSource == 1 && now - m_lastTick > 0.5) m_phaseSource = 0;
        Publish(now);
    }

    // Brings the schedule to the boundary b (any boundary of the wanted grid) at the display period.
    void Follow(double b, double display, double now)
    {
        b += std::ceil((now - b) / display) * display - display;   // the boundary in force now, not a future one
        AcquireSRWLockExclusive(&g_lock);
        const double u = (b - g_sched.epoch) / g_sched.period;
        const double err = u - std::round(u);
        m_offPhase = std::fabs(err) > 0.25 ? m_offPhase + 1 : 0;
        if (!m_locked || std::fabs(display / g_sched.period - 1) > 0.01 || m_offPhase >= 16) {   // 16: not for a passing hitch
            d2j::anchor(g_sched, b, display, now);
            m_locked = true;
            m_offPhase = 0;
            ++m_anchors;
        } else if (std::fabs(err) <= 0.25) {
            d2j::steer(g_sched, b, 0.1, 0.02);
        }
        ReleaseSRWLockExclusive(&g_lock);
        m_phaseSource = 1;
    }

    // The display period: the HMD's own frequency, else the bridge's tick spacing, else 90 Hz.
    double DisplayPeriod() const
    {
        if (m_displayHz > 0) return 1.0 / m_displayHz;
        if (m_tickPeriod > 0) return m_tickPeriod;
        return 1.0 / 90;
    }

    void ReadDisplay(double now)
    {
        if (m_props) {
            float hz = 0;
            vr::PropertyRead_t r{};
            r.prop = vr::Prop_DisplayFrequency_Float;
            r.pvBuffer = &hz;
            r.unBufferSize = sizeof hz;
            const vr::PropertyContainerHandle_t c = m_props->TrackedDeviceToPropertyContainer(vr::k_unTrackedDeviceIndex_Hmd);
            if (m_props->ReadPropertyBatch(c, &r, 1) == vr::TrackedProp_Success && r.eError == vr::TrackedProp_Success && r.unTag == vr::k_unFloatPropertyTag && hz > 30 && hz < 500) {
                if (std::fabs(hz - m_displayHz) > 0.01) Log("display %.3f Hz (HMD property)", hz);
                m_displayHz = hz;
            }
        }
        if (g_shared) {   // the smallest spacing over a second: a skipped tick only lengthens it
            const double t = g_shared->bridge.tickQpc;
            const uint64_t k = g_shared->bridge.ticks;
            if (m_tickRefCount && k > m_tickRefCount + 30 && t > m_tickRefAt) {
                const double p = (t - m_tickRefAt) / double(k - m_tickRefCount);
                if (p > 3e-3 && p < 0.03 && (m_tickPeriod == 0 || p < m_tickPeriod || now - m_tickPeriodAt > 10)) {
                    m_tickPeriod = p;
                    m_tickPeriodAt = now;
                }
            }
            m_tickRefCount = k;
            m_tickRefAt = t;
        }
    }

    void Publish(double now)
    {
        if (!g_shared) return;
        D2JDriverBlock b{};
        AcquireSRWLockShared(&g_lock);
        b.enabled = g_cfg.enabled ? 1 : 0;
        b.requireBridge = g_cfg.requireBridge ? 1 : 0;
        b.pattern = g_cfg.pattern;
        const auto angles = d2jPictureAngles(g_shared, now, g_cfg.pixelRad);
        b.pixelRad = angles.x;
        b.pixelRadY = angles.y;
        b.epoch = g_sched.epoch;
        b.period = g_sched.period;
        b.base = g_sched.base;
        ReleaseSRWLockShared(&g_lock);
        b.pid = int32_t(GetCurrentProcessId());
        b.locked = m_locked ? 1 : 0;
        b.phaseSource = m_phaseSource;
        b.displayPeriod = DisplayPeriod();
        b.beatQpc = now;
        strncpy_s(b.revision, kRevision, _TRUNCATE);
        d2jWriteDriver(g_shared, b);
    }

private:
    void ReadConfig(bool first)
    {
        g_logging = GetPrivateProfileIntW(L"DLSSFLOW3", L"logging", 0, (g_folder + L"\\control.ini").c_str()) != 0;
        const std::wstring ini = g_folder + L"\\jitter.ini";
        Config c;
        c.enabled = GetPrivateProfileIntW(L"jitter", L"enabled", 0, ini.c_str()) != 0;
        const int pattern = int(GetPrivateProfileIntW(L"jitter", L"pattern", d2j::kHalton57, ini.c_str()));
        c.pattern = pattern == d2j::kHalton16 || pattern == d2j::kSquare4 ? pattern : d2j::kHalton57;
        c.requireBridge = GetPrivateProfileIntW(L"jitter", L"requireBridge", 1, ini.c_str()) != 0;
        c.boundary = std::clamp<int>(int(GetPrivateProfileIntW(L"jitter", L"boundaryPermille", 400, ini.c_str())), 0, 1000) * 1e-3;
        c.owner = uint32_t(GetPrivateProfileIntW(L"jitter", L"owner", 0, ini.c_str()));
        // A launcher that crashed leaves enabled=1 behind: without its process there is no jitter.
        if (c.enabled && c.owner) {
            HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, c.owner);
            const bool alive = process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
            if (process) CloseHandle(process);
            if (!alive) {
                if (!m_ownerGone) Log("owner process %u has gone; jitter off", c.owner);
                c.enabled = false;
            }
            m_ownerGone = !alive;
        } else m_ownerGone = false;
        const int milli = std::clamp<int>(int(GetPrivateProfileIntW(L"jitter", L"pixelMilliDeg", 146, ini.c_str())), 1, 5000);
        c.pixelRad = milli * 1e-3 * 3.14159265358979323846 / 180;
        if (!first && !(c != m_cfg)) return;
        m_cfg = c;
        AcquireSRWLockExclusive(&g_lock);
        g_cfg = c;
        ReleaseSRWLockExclusive(&g_lock);
        Log("config enabled=%d pattern=%d pixelMilliDeg=%d boundary=%.3f requireBridge=%d owner=%u", c.enabled, c.pattern, milli, c.boundary, c.requireBridge, c.owner);
    }

    vr::IVRServerDriverHost *m_host = nullptr;
    vr::IVRProperties *m_props = nullptr;
    double m_displayHz = 0, m_tickPeriod = 0, m_tickPeriodAt = 0, m_tickRefAt = 0, m_lastTick = 0;
    uint64_t m_tickRefCount = 0;
    int m_phaseSource = 0;
    bool m_ownerGone = false;
    Config m_cfg;
    double m_configAt = -1e9, m_stampAt = -1e9;
    uint64_t m_stamp = 0;
    bool m_locked = false;
    uint64_t m_anchors = 0;
    int m_offPhase = 0;
};

Provider g_provider;

} // namespace

extern "C" __declspec(dllexport) void *HmdDriverFactory(const char *name, int *ret)
{
    if (name && strcmp(name, vr::IServerTrackedDeviceProvider_Version) == 0) return &g_provider;
    if (ret) *ret = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}

// Test hooks (tests/jitter_driver_test.cpp). What the last jittered HMD update used:
struct D2JDebug { uint32_t size; int32_t hooks; uint64_t updates, applied; int64_t lastSlot; double lastPx, lastPy; int32_t locked; double epoch, period; int64_t base; uint64_t anchors; double displayPeriod; int32_t phaseSource, gate; };
extern "C" __declspec(dllexport) int d2j_debug(D2JDebug *out)
{
    if (!out || out->size != sizeof(D2JDebug)) return -1;
    out->hooks = g_hooks;
    out->updates = g_updates.load();
    out->applied = g_applied.load();
    out->lastSlot = g_lastSlot.load();
    uint64_t bx = g_lastQx.load(), by = g_lastQy.load();
    memcpy(&out->lastPx, &bx, 8);
    memcpy(&out->lastPy, &by, 8);
    AcquireSRWLockShared(&g_lock);
    out->locked = g_sched.locked ? 1 : 0;
    out->epoch = g_sched.epoch;
    out->period = g_sched.period;
    out->base = g_sched.base;
    ReleaseSRWLockShared(&g_lock);
    out->anchors = g_provider.Anchors();
    out->displayPeriod = g_provider.DisplayPeriodNow();
    out->phaseSource = g_provider.PhaseSource();
    out->gate = g_gateOpen.load();
    return 0;
}
// The virtual clock: every later QpcSeconds() returns t (seconds), 0 returns to the real clock. Refused unless the
// process runs with a test's own shared-memory name (D2J_SHARED_NAME), which a live SteamVR never sets.
extern "C" __declspec(dllexport) int d2j_test_clock(double t)
{
    if (!GetEnvironmentVariableW(L"D2J_SHARED_NAME", nullptr, 0)) return -1;
    uint64_t v = 0;
    if (t != 0) memcpy(&v, &t, 8);
    g_testClock.store(v, std::memory_order_relaxed);
    return 0;
}
