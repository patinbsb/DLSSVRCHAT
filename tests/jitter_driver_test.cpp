// Pose-jitter driver offline test: the core math (src/jitter_core.h) and the built driver DLL (driver_dlssflow3jitter.dll)
// loaded against a fake vrserver host. Every time the driver reads comes from a virtual clock the test drives
// (d2j_test_clock), so no check depends on how fast this machine runs or what else it runs. Checks:
//   core:   Halton phases, quaternion composition, slot continuity across anchors, steering, Halton(5,7) coverage;
//   hook:   the HMD pose is post-multiplied by exactly J(slot), other devices and the disabled state pass through
//           unchanged, Cleanup removes the hook;
//   ticks:  with a bridge stamping compositor ticks (D2_DISPLAY_HZ, default 144) in shared memory, slots follow the display period, a boundary
//           sits 0.4 of a period after each tick stamp, the pose reads of VRChat, the compositor and the bridge's own
//           slot lookup fall in one slot at every tick, a missed run of ticks does not re-anchor the schedule;
//   safety: no jitter before the bridge's permission, jitter stops within 300 ms of the bridge stopping and once the
//           owner process has gone; the virtual clock is refused without a test's own shared-memory name.
// Usage: dlssflow3_jitter_driver_test [path to driver_dlssflow3jitter.dll]
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "openvr_driver.h"
#include "jitter_core.h"
#include "jitter_shared.h"
#include "unjitter.h"

namespace {

int g_fail = 0;
void Check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}
bool Near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

class FakeHost : public vr::IVRServerDriverHost {
public:
    vr::DriverPose_t last{};
    uint32_t lastWhich = ~0u, lastSize = 0, calls = 0;
    bool TrackedDeviceAdded(const char *, vr::ETrackedDeviceClass, vr::ITrackedDeviceServerDriver *) override { return false; }
    __declspec(noinline) void TrackedDevicePoseUpdated(uint32_t which, const vr::DriverPose_t &pose, uint32_t size) override
    {
        last = pose;
        lastWhich = which;
        lastSize = size;
        ++calls;
    }
    void VsyncEvent(double) override {}
    void VendorSpecificEvent(uint32_t, vr::EVREventType, const vr::VREvent_Data_t &, double) override {}
    bool IsExiting() override { return false; }
    bool PollNextEvent(vr::VREvent_t *, uint32_t) override { return false; }
    void GetRawTrackedDevicePoses(float, vr::TrackedDevicePose_t *, uint32_t) override {}
    void RequestRestart(const char *, const char *, const char *, const char *) override {}
    uint32_t GetFrameTimings(vr::Compositor_FrameTiming *, uint32_t) override { return 0; }
    void SetDisplayEyeToHead(uint32_t, const vr::HmdMatrix34_t &, const vr::HmdMatrix34_t &) override {}
    void SetDisplayProjectionRaw(uint32_t, const vr::HmdRect2_t &, const vr::HmdRect2_t &) override {}
    void SetRecommendedRenderTargetSize(uint32_t, uint32_t, uint32_t) override {}
};

// The HMD's display frequency property: unknown until hz is set.
class FakeProperties : public vr::IVRProperties {
public:
    float hz = 0;
    vr::ETrackedPropertyError ReadPropertyBatch(vr::PropertyContainerHandle_t, vr::PropertyRead_t *batch, uint32_t count) override
    {
        for (uint32_t i = 0; i < count; ++i) {
            vr::PropertyRead_t &r = batch[i];
            if (r.prop == vr::Prop_DisplayFrequency_Float && hz > 0 && r.unBufferSize >= sizeof(float)) {
                memcpy(r.pvBuffer, &hz, sizeof(float));
                r.unTag = vr::k_unFloatPropertyTag;
                r.unRequiredBufferSize = sizeof(float);
                r.eError = vr::TrackedProp_Success;
            } else r.eError = vr::TrackedProp_UnknownProperty;
        }
        return vr::TrackedProp_Success;
    }
    vr::ETrackedPropertyError WritePropertyBatch(vr::PropertyContainerHandle_t, vr::PropertyWrite_t *, uint32_t) override { return vr::TrackedProp_Success; }
    const char *GetPropErrorNameFromEnum(vr::ETrackedPropertyError) override { return ""; }
    vr::PropertyContainerHandle_t TrackedDeviceToPropertyContainer(vr::TrackedDeviceIndex_t device) override { return device + 1; }
};

class FakeContext : public vr::IVRDriverContext {
public:
    FakeHost *host;
    FakeProperties props;
    explicit FakeContext(FakeHost *h) : host(h) {}
    void *GetGenericInterface(const char *version, vr::EVRInitError *err) override
    {
        if (!strcmp(version, vr::IVRProperties_Version)) return &props;
        if (!strcmp(version, vr::IVRServerDriverHost_Version) || !strcmp(version, "IVRServerDriverHost_005")) return host;
        if (err) *err = vr::VRInitError_Init_InterfaceNotFound;
        return nullptr;
    }
    vr::DriverHandle_t GetDriverHandle() override { return 1; }
};

struct D2JDebug { uint32_t size; int32_t hooks; uint64_t updates, applied; int64_t lastSlot; double lastPx, lastPy; int32_t locked; double epoch, period; int64_t base; uint64_t anchors; double displayPeriod; int32_t phaseSource, gate; };
using DebugFn = int (*)(D2JDebug *);
using ClockFn = int (*)(double);

void WriteIni(const std::wstring &folder, const std::string &text)
{
    std::ofstream f(folder + L"\\jitter.ini", std::ios::trunc);
    f << text;
}

void CoreTests()
{
    const double kPeriod = 1.0 / 144;
    double px, py;
    d2j::patternOffset(d2j::kHalton16, 0, px, py);
    Check(Near(px, 0.0, 1e-12) && Near(py, 1.0 / 3 - .5, 1e-12), "core: slot 0 of Halton(2,3) is index 1 minus 0.5");
    bool range = true, distinct = true;
    for (int s = 0; s < 16; ++s) {
        d2j::patternOffset(d2j::kHalton16, s, px, py);
        range &= px >= -.5 && px <= .5 && py >= -.5 && py <= .5;
        for (int t = 0; t < s; ++t) {
            double qx, qy;
            d2j::patternOffset(d2j::kHalton16, t, qx, qy);
            distinct &= !(Near(px, qx, 1e-9) && Near(py, qy, 1e-9));
        }
    }
    Check(range && distinct, "core: 16 distinct phases within half a pixel");
    const double pixelRad = 0.146 * 3.14159265358979323846 / 180;
    const d2j::Quat j = d2j::jitterRotation(d2j::kHalton57, 5, pixelRad, &px, &py);
    const double angle = 2 * std::acos(std::min(1.0, j.w));
    Check(Near(angle, std::hypot(px, py) * pixelRad, 1e-12), "core: J angle is the pattern offset times the pixel angle");
    const d2j::Quat q0 = d2j::fromRotationVector(.3, -.2, .1);
    const d2j::Quat back = d2j::mul(d2j::mul(q0, j), {j.w, -j.x, -j.y, -j.z});
    Check(Near(back.w, q0.w, 1e-12) && Near(back.x, q0.x, 1e-12) && Near(back.y, q0.y, 1e-12) && Near(back.z, q0.z, 1e-12), "core: (q J) J^-1 = q");

    d2j::Schedule s;
    d2j::anchor(s, 100.0, kPeriod, 100.0);
    const int64_t s0 = d2j::slotAt(s, 100.0 + .5 * kPeriod);   // numbering continues from free-running
    const int64_t a = d2j::slotAt(s, 100.0 + 10.5 * kPeriod) - s0;
    d2j::anchor(s, 100.0 + 10 * kPeriod + 1e-4, kPeriod * (1 + 1e-5), 100.0 + 10.2 * kPeriod);
    const int64_t b = d2j::slotAt(s, 100.0 + 10.5 * kPeriod) - s0;
    Check(a == 10 && b == 10, "core: re-anchoring near a boundary keeps slot numbers");
    const double err = d2j::anchor(s, 100.0 + 20.3 * kPeriod, kPeriod, 100.0 + 20.4 * kPeriod);
    Check(Near(err, .3 - 1e-4 / kPeriod, .01) && d2j::slotAt(s, 100.0 + 20.8 * kPeriod) - s0 == 20, "core: a shifted anchor reports its shift and stays continuous");
    // Boundaries move 0.4 period later while `now` sits in the gap: the new numbering would say 4 where the old said 5,
    // so it moves ahead and slot 5 ends at the new boundary 5.4.
    d2j::Schedule m;
    d2j::anchor(m, 0.0, kPeriod, 0.0);
    const int64_t first = d2j::slotAt(m, 0.5 * kPeriod);
    const double now = 5.2 * kPeriod;
    const int64_t was = d2j::slotAt(m, now);
    d2j::anchor(m, 4.4 * kPeriod, kPeriod, now);
    Check(d2j::slotAt(m, now) == was && d2j::slotAt(m, 5.3 * kPeriod) == was && d2j::slotAt(m, 5.45 * kPeriod) == was + 1 && d2j::slotAt(m, 6.45 * kPeriod) == was + 2,
          "core: a later boundary never steps the slot number back");
    d2j::Schedule fr;   // free-running from QPC 0
    const int64_t freeSlot = d2j::slotAt(fr, 1000.0);
    d2j::anchor(fr, 1000.0 - .3 * kPeriod, kPeriod, 1000.0);
    Check(d2j::slotAt(fr, 1000.0) >= freeSlot && first == 0, "core: the first anchor continues the free-running numbering");
    // VRChat renders every 1st, 2nd, 3rd or 4th slot. Any 35 slots it renders must put 7 samples in each fifth of the
    // pixel in x and 5 in each seventh in y (Halton(2,3) at a step of 2 leaves half the pixel empty in x).
    {
        bool even = true;
        for (int step = 1; step <= 4; ++step)
            for (int start : {0, 3, 100, 6100}) {
                int cx[5] = {}, cy[7] = {};
                for (int k = 0; k < 35; ++k) {
                    d2j::patternOffset(d2j::kHalton57, start + int64_t(k) * step, px, py);
                    if (px < -.5 || px >= .5 || py < -.5 || py >= .5) even = false;
                    cx[std::min(4, int((px + .5) * 5 + 1e-9))]++;
                    cy[std::min(6, int((py + .5) * 7 + 1e-9))]++;
                }
                for (int c : cx) even &= c == 7;
                for (int c : cy) even &= c == 5;
            }
        int half[2] = {};
        for (int k = 0; k < 16; ++k) { d2j::patternOffset(d2j::kHalton16, 2 * k, px, py); half[px < 0 ? 0 : 1]++; }
        Check(even, "core: Halton(5,7) covers the pixel evenly at steps of 1 to 4 slots");
        Check(half[0] <= 1 || half[1] <= 1, "core: (Halton(2,3) at a step of 2 leaves half the pixel empty, the reason for it)");
    }
    {
        d2j::Schedule st;
        d2j::anchor(st, 50.0, kPeriod, 50.0);
        const int64_t before = d2j::slotAt(st, 50.0 + 7.5 * kPeriod);
        double e = 0;
        for (int i = 0; i < 200; ++i) e = d2j::steer(st, 50.0 + .2 * kPeriod, .1, .02);
        Check(Near(e, 0, 1e-3) && d2j::slotAt(st, 50.0 + 7.7 * kPeriod) == before, "core: steering reaches a moved boundary and keeps slot numbers");
    }
}

} // namespace

int main(int argc, char **argv)
{
    CoreTests();

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    std::wstring dll = argc > 1 ? std::wstring(argv[1], argv[1] + strlen(argv[1])) : dir + L"\\driver_dlssflow3jitter.dll";
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring folder = std::wstring(tmp) + L"d3j-test-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(folder.c_str(), nullptr);
    SetEnvironmentVariableW(L"D2J_FOLDER", folder.c_str());
    // A shared-memory name of this test's own: a live SteamVR session is never touched.
    const std::wstring sharedName = L"Local\\DLSSFLOW3.jitter.test." + std::to_wstring(GetCurrentProcessId());
    SetEnvironmentVariableW(L"D2J_SHARED_NAME", sharedName.c_str());
    HANDLE sharedMap = nullptr;
    D2JShared *shared = d2jOpen(sharedMap);
    Check(shared != nullptr, "shared memory opens");
    if (!shared) return 1;
    {
        d2u::Link link;
        double lt = 100.0;
        bool stampOk = true;
        for (int v = 0; v < 10; ++v) {
            const double t0 = lt + v * 0.0125;
            link.call(t0 + 0.0000, 0);
            link.call(t0 + 0.0002, 0);
            link.call(t0 + 0.0004, 0);
            link.call(t0 + 0.0010, 1);
            link.call(t0 + 0.0012, 1);
            link.call(t0 + 0.0014, 1);
            stampOk &= Near(link.tick, t0, 1e-12);
        }
        Check(link.ticks == 10 && stampOk, "unjitter: 3+3 sub-draws per 80 Hz VSync count as one tick stamped at first draw");
        const uint64_t beforeMono = link.ticks;
        for (int v = 0; v < 5; ++v) link.call(lt + 1.0 + v * (1.0 / 144.0), 0);
        Check(link.ticks == beforeMono + 5, "unjitter: back-to-back mono eye draws at 144 Hz each start a new tick");
        shared->bridge = {};
    }
    const int milli = 146;
    auto ini = [&](bool enabled, bool requireBridge, uint32_t owner = 0) {
        WriteIni(folder, "[jitter]\nenabled=" + std::to_string(enabled ? 1 : 0) + "\npattern=2\npixelMilliDeg=" + std::to_string(milli) + "\nboundaryPermille=400\nrequireBridge=" +
                             std::to_string(requireBridge ? 1 : 0) + (owner ? "\nowner=" + std::to_string(owner) : std::string()) + "\n");
    };
    ini(false, false);

    HMODULE mod = LoadLibraryW(dll.c_str());
    Check(mod != nullptr, "driver: DLL loads");
    if (!mod) return 1;
    auto factory = reinterpret_cast<void *(*)(const char *, int *)>(GetProcAddress(mod, "HmdDriverFactory"));
    auto debug = reinterpret_cast<DebugFn>(GetProcAddress(mod, "d2j_debug"));
    auto clock = reinterpret_cast<ClockFn>(GetProcAddress(mod, "d2j_test_clock"));
    Check(factory && debug && clock, "driver: exports HmdDriverFactory, d2j_debug and d2j_test_clock");
    if (!factory || !debug || !clock) return 1;
    // The virtual clock: refused without a test's shared-memory name, then set for the rest of the run.
    SetEnvironmentVariableW(L"D2J_SHARED_NAME", nullptr);
    const int refused = clock(5000.0);
    SetEnvironmentVariableW(L"D2J_SHARED_NAME", sharedName.c_str());
    Check(refused == -1, "clock: refused without a test's own shared-memory name");
    double T = 5000.0;
    auto at = [&](double t) { T = t; clock(T); };
    Check(clock(T) == 0, "clock: set");

    int err = 0;
    Check(factory("IVRWatchdogProvider_001", &err) == nullptr && err == vr::VRInitError_Init_InterfaceNotFound, "driver: refuses other interfaces");
    auto *provider = static_cast<vr::IServerTrackedDeviceProvider *>(factory(vr::IServerTrackedDeviceProvider_Version, &err));
    Check(provider != nullptr, "driver: provides IServerTrackedDeviceProvider_004");
    if (!provider) return 1;

    FakeHost host;
    FakeContext ctx(&host);
    Check(provider->Init(&ctx) == vr::VRInitError_None, "driver: Init succeeds");
    D2JDebug d{sizeof d};
    debug(&d);
    Check(d.hooks == 1, "driver: one hook (005 and 006 share the function)");

    vr::IVRServerDriverHost *volatile hp = &host;
    vr::DriverPose_t pose{};
    pose.poseIsValid = true;
    pose.qWorldFromDriverRotation = {1, 0, 0, 0};
    const d2j::Quat q0 = d2j::fromRotationVector(.1, .7, -.05);
    pose.qDriverFromHeadRotation = {q0.w, q0.x, q0.y, q0.z};
    pose.vecPosition[1] = 1.6;
    const double pixelRad = milli * 1e-3 * 3.14159265358979323846 / 180;
    auto exactAngles = [&](int64_t slot, D2JAngles angles) {
        double px, py;
        d2j::patternOffset(d2j::kHalton57, slot, px, py);
        const d2j::Quat want = d2j::mul(q0, d2j::fromRotationVector(py * angles.y, px * angles.x, 0));
        const auto &got = host.last.qDriverFromHeadRotation;
        return Near(got.w, want.w, 1e-15) && Near(got.x, want.x, 1e-15) && Near(got.y, want.y, 1e-15) && Near(got.z, want.z, 1e-15);
    };
    auto exact = [&](int64_t slot) { return exactAngles(slot,{pixelRad,pixelRad}); };

    provider->RunFrame();
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    Check(host.calls == 1 && !memcmp(&host.last, &pose, sizeof pose) && host.lastSize == sizeof pose, "hook: disabled passes the HMD pose unchanged");

    // Enabled without the bridge requirement (the launcher's shimmer step): every HMD pose is q J(slot).
    ini(true, false);
    at(T + 1.1);
    provider->RunFrame();
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    {
        Check(d.applied == 1 && exact(d.lastSlot), "hook: HMD qDriverFromHead becomes q J(slot) exactly");
        vr::DriverPose_t rest = host.last;
        rest.qDriverFromHeadRotation = pose.qDriverFromHeadRotation;
        Check(!memcmp(&rest, &pose, sizeof pose), "hook: nothing else in the HMD pose changes");
    }
    hp->TrackedDevicePoseUpdated(3, pose, sizeof pose);
    Check(host.lastWhich == 3 && !memcmp(&host.last, &pose, sizeof pose), "hook: other devices pass unchanged");

    // ---- A bridge stamps compositor ticks at the display rate (D2_DISPLAY_HZ, default 144; Build.ps1 also runs 80, the
    // install target); the HMD reports the same rate; VRChat reads its poses 1.4 ms before every second stamp, the
    // compositor 0.5 ms before every stamp. SteamVR calls RunFrame about every millisecond.
    double hz = 144;
    {
        char v[32]{};
        if (GetEnvironmentVariableA("D2_DISPLAY_HZ", v, sizeof v)) hz = atof(v);
        Check(hz >= 60 && hz <= 240, "ticks: D2_DISPLAY_HZ is 60 to 240");
        if (!(hz >= 60 && hz <= 240)) return 1;
        printf("     display rate %.1f Hz\n", hz);
    }
    ctx.props.hz = float(hz);
    ini(true, true);
    at(T + 1.1);
    provider->RunFrame();
    debug(&d);
    const uint64_t appliedBefore = d.applied;
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    Check(d.applied == appliedBefore && d.gate == 0 && !memcmp(&host.last, &pose, sizeof pose), "ticks: no jitter before the bridge says it can remove it");

    const double display = (1.0 / double(float(hz))) * (1 + 2e-5);   // the real vsync is never exactly the nominal rate
    const double t0 = T + 0.01;
    std::vector<double> ticks;
    int64_t next = 0, last = -1;
    bool forward = true, exactJ = true;
    uint64_t anchorsAtHitch = 0, anchorsAfterHitch = 0;
    const double hitchFrom = t0 + 3.0, hitchTo = hitchFrom + 0.05;   // the bridge misses 7 ticks (a compositor hitch)
    for (int step = 0; step < 4500 * 2; ++step) {
        const double now = t0 + step * 0.5e-3;
        at(now);
        while (t0 + next * display <= now) {   // the bridge's first eye draw of a tick
            const double stamp = t0 + next * display;
            if (!(stamp >= hitchFrom && stamp < hitchTo)) {
                shared->bridge.ticks = uint64_t(next + 1);
                shared->bridge.tickQpc = stamp;
                shared->bridge.readyUntilQpc = now + 0.25;
                if (now - t0 > 2.0 && now - t0 < 4.4) ticks.push_back(stamp);
            }
            ++next;
        }
        if (now >= hitchFrom && anchorsAtHitch == 0) { debug(&d); anchorsAtHitch = d.anchors; }
        if (step % 2 == 0) {
            hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
            debug(&d);
            if (now - t0 > 2.0) {
                if (d.lastSlot < last) forward = false;
                last = d.lastSlot;
                exactJ &= exact(d.lastSlot);
            }
            provider->RunFrame();
        }
    }
    debug(&d);
    anchorsAfterHitch = d.anchors;
    Check(d.gate == 1 && d.applied > appliedBefore + 3000, "ticks: jitter applied while the bridge renews its permission");
    Check(exactJ && forward, "ticks: the HMD pose is q J(slot) with the Halton(5,7) pattern, slots never step back");
    Check(d.phaseSource == 1 && Near(d.displayPeriod, 1.0 / double(float(hz)), 1e-7) && Near(d.period, 1.0 / double(float(hz)), 1e-7), "ticks: slots follow the HMD's display period and the bridge's ticks");
    Check(anchorsAfterHitch == anchorsAtHitch && anchorsAtHitch >= 1, "ticks: 50 ms without ticks does not re-anchor the schedule");
    {
        d2j::Schedule sch;
        sch.epoch = d.epoch;
        sch.period = d.period;
        sch.base = d.base;
        size_t same = 0, stepOne = 0, pairs = 0;
        double phaseSum = 0, least = 1;
        for (size_t i = 0; i < ticks.size(); ++i) {
            const int64_t app = d2j::slotAt(sch, ticks[i] - 1.4e-3), comp = d2j::slotAt(sch, ticks[i] - .5e-3), late = d2j::slotAt(sch, ticks[i] + 2e-3);
            if (app == comp && comp == late) ++same;
            if (i && ticks[i] - ticks[i - 1] < 1.5 * display) { ++pairs; if (d2j::slotAt(sch, ticks[i]) == d2j::slotAt(sch, ticks[i - 1]) + 1) ++stepOne; }
            const double u = (ticks[i] - sch.epoch) / sch.period, f = u - std::floor(u);   // the stamp's place in its slot
            phaseSum += f;
            least = std::min(least, std::min(f, 1 - f));
        }
        printf("     %zu ticks: VRChat's read, the compositor's read and the last eye draw in one slot at %zu; stamp %.3f of a slot after its boundary (want 0.600), never closer than %.3f to one\n",
               ticks.size(), same, phaseSum / std::max<size_t>(ticks.size(), 1), least);
        // 2.4 s of ticks less the 50 ms hitch: 338 at 144 Hz, 188 at 80 Hz.
        const size_t enough = size_t(2.0 * hz);
        Check(ticks.size() > enough && same == ticks.size(), "ticks: every tick's pose reads and eye draws share one slot");
        Check(pairs > enough && stepOne == pairs, "ticks: one slot per display tick");
        Check(Near(phaseSum / std::max<size_t>(ticks.size(), 1), .6, .03) && least > .3, "ticks: a boundary 0.4 of a period after each tick stamp");
    }
    Check(shared->driver.enabled == 1 && shared->driver.pattern == d2j::kHalton57 && Near(shared->driver.period, d.period, 1e-12) && shared->hook.applyQpc > shared->hook.passQpc && !strcmp(shared->driver.revision, "dlssflow3-1"),
          "ticks: the driver publishes its schedule and that the latest pose was jittered");

    // The bridge has stopped: its permission runs out after 250 ms.
    at(T + 0.3);
    const uint64_t appliedStopped = d.applied;
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    Check(d.applied == appliedStopped && d.gate == 0 && !memcmp(&host.last, &pose, sizeof pose) && shared->hook.passQpc > shared->hook.applyQpc, "safety: jitter stops within 300 ms of the bridge stopping");

    // The owner (launcher) has gone: no jitter even without the bridge requirement.
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    wchar_t cmd[] = L"cmd.exe /c exit";
    DWORD gone = 0;
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 5000);
        gone = pi.dwProcessId;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    ini(true, false, gone);
    at(T + 1.1);
    provider->RunFrame();
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    Check(gone != 0 && d.applied == appliedStopped && !memcmp(&host.last, &pose, sizeof pose), "safety: no jitter once the owner process has gone");
    ini(true, false, GetCurrentProcessId());
    at(T + 1.1);
    provider->RunFrame();
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    Check(d.applied == appliedStopped + 1 && exact(d.lastSlot), "safety: jitter with a living owner (requireBridge=0)");

    // Exercise two verified eye sizes with different horizontal and vertical focal lengths.
    bool matched = true;
    // A new calibration takes effect at the next slot, so each pose comes at least one display period later
    // (7 ms at 144 Hz as before, 12.6 ms at 80 Hz).
    const double poseStep = std::max(.007, d.period * 1.01);
    for (int w : {2016,1344}) {
        const int h = w == 2016 ? 2240 : 1494;
        const D2JAngles want{2/(.772*w),2/(.709*h)};
        d2jWritePicture(shared,0,want,T);
        d2jWritePicture(shared,1,{want.x*1.02,want.y*1.02},T);
        for (int tick=1; tick<=10; ++tick) {
            at(T + poseStep);
            provider->RunFrame();
            hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
            debug(&d);
            D2JAngles applied{};
            matched &= exactAngles(d.lastSlot,want) && d2jReadApplied(shared,applied) &&
                       applied.x==want.x && applied.y==want.y &&
                       shared->driver.pixelRad==want.x && shared->driver.pixelRadY==want.y;
        }
    }
    Check(matched, "verified picture: both axes follow the new eye size on the next pose and match every pose in the test");
    d2j::Schedule finalSchedule;
    finalSchedule.epoch = d.epoch;
    finalSchedule.period = d.period;
    finalSchedule.base = d.base;
    const double nextBoundary = finalSchedule.epoch + (d.lastSlot-finalSchedule.base+1)*finalSchedule.period;
    const D2JAngles first{.001,.0011}, second{.002,.0021};
    at(nextBoundary + finalSchedule.period*.25);
    d2jWritePicture(shared,0,first,T);
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    const auto firstSlot = d.lastSlot;
    at(T + finalSchedule.period*.25);
    d2jWritePicture(shared,0,second,T);
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    const bool sameSlot = d.lastSlot == firstSlot && exactAngles(d.lastSlot,first);
    at(T + finalSchedule.period);
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    Check(sameSlot && d.lastSlot == firstSlot + 1 && exactAngles(d.lastSlot,second),
          "verified picture: a calibration change keeps the current slot's angles and takes effect next slot");
    at(T + .251);
    provider->RunFrame();
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    debug(&d);
    Check(exact(d.lastSlot) && shared->driver.pixelRad==pixelRad && shared->driver.pixelRadY==pixelRad,
          "verified picture: stale eye calibration falls back to jitter.ini");

    provider->Cleanup();
    Check(shared->driver.pid == 0 && shared->driver.enabled == 0, "cleanup: the driver's shared block is cleared");
    host.calls = 0;
    hp->TrackedDevicePoseUpdated(0, pose, sizeof pose);
    Check(host.calls == 1 && !memcmp(&host.last, &pose, sizeof pose), "cleanup: hook removed, poses pass unchanged");
    clock(0);

    printf("%s (%d failed)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}
