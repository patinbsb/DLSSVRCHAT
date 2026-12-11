#pragma once
// Pose-jitter phase B (updates/pose-jitter-b): shared memory between the jitter driver (inside
// vrserver), the bridge (inside vrcompositor) and the launcher. Plain C layout, aligned 8-byte
// fields, so MSVC builds of all three agree.
//
// The driver publishes the slot schedule it applies to the HMD pose. The bridge reads it at every
// compositor tick to know which jitter the compositor's display pose carries, and removes it from
// the picture (src/unjitter.h). The bridge publishes when each compositor tick starts; the driver
// places its slot boundaries away from those ticks, and applies jitter only while the bridge says
// it can remove it (readyUntilQpc), unless jitter.ini requireBridge=0.
//
// All times are QueryPerformanceCounter seconds (ticks / frequency as a double), the same in every
// process on the machine.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <string.h>

#define D2J_SHARED_DEFAULT_NAME L"Local\\DLSSFLOW3.jitter.v2"

enum : uint32_t { kD2JMagic = 0x314A3244u /* "D2J1" */, kD2JLayout = 2 };

#pragma pack(push, 8)
struct D2JAngles {
    double x, y;
    bool valid() const { return x > 0 && x < .01 && y > 0 && y < .01; }
};

// Written by the driver's RunFrame under a seqlock (seq is odd while it is being written).
struct D2JDriverBlock {
    volatile long seq;
    int32_t pid;
    int32_t enabled;          // jitter.ini enabled, and the owner process is alive
    int32_t requireBridge;    // jitter is applied only while bridge.readyUntilQpc is in the future
    int32_t pattern;          // jitter_core.h Pattern
    int32_t locked;           // the schedule follows a measured phase
    int32_t phaseSource;      // 0 none, 1 the bridge's ticks, 2 SteamVR frame timings
    int32_t reserved;
    double pixelRad, pixelRadY; // angular size of one pattern pixel along each eye axis
    double epoch, period;     // jitter_core.h Schedule
    int64_t base;
    double displayPeriod;     // the display period the slots follow
    double beatQpc;           // the driver's last RunFrame
    char revision[32];
};
// Written by the pose hook at every HMD pose update.
struct D2JHookBlock {
    volatile int64_t lastSlot;        // the slot of the last jittered update
    volatile double applyQpc;         // when the last update was jittered
    volatile double passQpc;          // when the last update was passed through unchanged
    volatile uint64_t applied, updates;
    volatile long angleSeq;           // the applied angles and applyQpc belong to one update
    D2JAngles angles;
};
struct D2JPictureBlock {
    volatile long seq;
    D2JAngles angles;
    double verifiedQpc;
};
// Written by the bridge at every eye draw.
struct D2JBridgeBlock {
    volatile double tickQpc;          // the first eye draw of the latest compositor tick
    volatile uint64_t ticks;
    volatile double readyUntilQpc;    // the bridge removes the jitter from every draw before this
    volatile int64_t unjitterSlot;    // the slot it last removed (diagnostic)
    volatile int32_t pid;
    volatile int32_t unjitterActive;  // the last draw had a jitter removed (diagnostic)
    D2JPictureBlock picture[2];       // verified horizontal/vertical pixel angles for each eye
};
// Offline tests only: the bridge takes this slot instead of the schedule's.
struct D2JTestBlock {
    volatile int32_t forceOn;
    int32_t reserved;
    volatile int64_t forceSlot;
};
struct D2JShared {
    uint32_t magic, layout, size, reserved;
    D2JDriverBlock driver;
    D2JHookBlock hook;
    D2JBridgeBlock bridge;
    D2JTestBlock test;
};
#pragma pack(pop)

inline double d2jQpcSeconds()
{
    static const double inv = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / double(f.QuadPart); }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) * inv;
}

// Opens the mapping, creating it when it does not exist yet (whichever process starts first).
// D2J_SHARED_NAME overrides the name, so offline tests never meet a live SteamVR session.
// Returns null when it cannot be mapped or another layout owns the name.
inline D2JShared *d2jOpen(HANDLE &map)
{
    wchar_t name[128];
    const DWORD n = GetEnvironmentVariableW(L"D2J_SHARED_NAME", name, 128);
    if (n == 0 || n >= 128) wcscpy_s(name, D2J_SHARED_DEFAULT_NAME);
    map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(D2JShared), name);
    if (!map) return nullptr;
    const bool fresh = GetLastError() != ERROR_ALREADY_EXISTS;
    auto *p = static_cast<D2JShared *>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(D2JShared)));
    if (!p) { CloseHandle(map); map = nullptr; return nullptr; }
    if (fresh || p->magic == 0) {   // (a new mapping is zero-filled)
        p->layout = kD2JLayout;
        p->size = sizeof(D2JShared);
        MemoryBarrier();
        p->magic = kD2JMagic;
    }
    if (p->magic != kD2JMagic || p->layout != kD2JLayout || p->size != sizeof(D2JShared)) {
        UnmapViewOfFile(p);
        CloseHandle(map);
        map = nullptr;
        return nullptr;
    }
    return p;
}

inline void d2jClose(HANDLE &map, D2JShared *&p)
{
    if (p) UnmapViewOfFile(p);
    if (map) CloseHandle(map);
    p = nullptr;
    map = nullptr;
}

inline void d2jWriteDriver(D2JShared *s, const D2JDriverBlock &value)
{
    InterlockedIncrement(&s->driver.seq);
    memcpy(reinterpret_cast<char *>(&s->driver) + sizeof(long), reinterpret_cast<const char *>(&value) + sizeof(long), sizeof(D2JDriverBlock) - sizeof(long));
    InterlockedIncrement(&s->driver.seq);
}

inline bool d2jReadDriver(const D2JShared *s, D2JDriverBlock &out)
{
    for (int tries = 0; tries < 16; ++tries) {
        const long a = s->driver.seq;
        if (a & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        memcpy(&out, &s->driver, sizeof out);
        MemoryBarrier();
        if (s->driver.seq == a) return true;
    }
    return false;
}

inline void d2jWritePicture(D2JShared* shared, int eye, D2JAngles angles, double now)
{
    auto& picture = shared->bridge.picture[eye];
    InterlockedIncrement(&picture.seq);
    picture.angles = angles;
    picture.verifiedQpc = now;
    InterlockedIncrement(&picture.seq);
}

inline D2JAngles d2jPictureAngles(const D2JShared* shared, double now, double fallback)
{
    if (shared) {
        // The HMD has a single pose. Prefer the left eye while fresh to avoid alternating
        // between two calibrations as the compositor draws the eyes.
        for (const auto& picture : shared->bridge.picture) {
            for (int tries=0; tries<16; ++tries) {
                const long seq = picture.seq;
                if (seq & 1) { YieldProcessor(); continue; }
                MemoryBarrier();
                const auto angles = picture.angles;
                const double stamp = picture.verifiedQpc;
                MemoryBarrier();
                if (seq != picture.seq) continue;
                if (stamp > 0 && now >= stamp && now - stamp <= .25 && angles.valid()) return angles;
                break;
            }
        }
    }
    return {fallback, fallback};
}

inline void d2jWriteApplied(D2JShared* shared, int64_t slot, D2JAngles angles, double now)
{
    auto& hook = shared->hook;
    for (int tries = 0; tries < 8; ++tries) {
        const long seq = hook.angleSeq;
        if (seq & 1) { YieldProcessor(); continue; }
        if (InterlockedCompareExchange(&hook.angleSeq, seq + 1, seq) == seq) {
            hook.lastSlot = slot;
            hook.angles = angles;
            hook.applyQpc = now;
            MemoryBarrier();
            InterlockedIncrement(&hook.angleSeq);
            return;
        }
    }
}

inline bool d2jReadApplied(const D2JShared* shared, D2JAngles& angles, int64_t* slot=nullptr)
{
    const auto& hook = shared->hook;
    for (int tries=0; tries<16; ++tries) {
        const long seq = hook.angleSeq;
        if (seq & 1) { YieldProcessor(); continue; }
        MemoryBarrier();
        angles = hook.angles;
        const int64_t appliedSlot = hook.lastSlot;
        const double applied = hook.applyQpc;
        const double passed = hook.passQpc;
        MemoryBarrier();
        if (seq == hook.angleSeq) {
            if (slot) *slot = appliedSlot;
            return applied > 0 && applied >= passed && angles.valid();
        }
    }
    return false;
}
