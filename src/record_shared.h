#pragma once
// Record button: shared memory between the bridge (inside vrcompositor) and the launcher. The bridge writes the left
// eye's jitter-free DLSS picture, already scaled to the video size and in BGRA byte order, into a ring of slots; the
// launcher's recorder (src/launcher_record.h) takes the newest complete slot, draws its HUD and encodes the video.
// Plain C layout, so the MSVC bridge and launcher agree. Times are QueryPerformanceCounter seconds (jitter_shared.h).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <string.h>

#define D2R_SHARED_NAME L"Local\\DLSSFLOW3.record.v2"

enum : uint32_t { kD2RMagic = 0x31523244u /* "D2R1" */, kD2RLayout = 2, kD2RSlots = 4, kD2RMaxW = 2048, kD2RMaxH = 2048, kD2RFrameRing = 512 };

#pragma pack(push, 8)
// One picture. seq is odd while the bridge writes it; a reader copies it and checks seq did not change.
struct D2RSlot {
    volatile long seq;
    uint32_t width, height;   // this picture's size (at most kD2RMaxW x kD2RMaxH), rows of width*4 bytes
    uint32_t mode;            // the bridge's mode when it was made (2 DLSS)
    double qpc;               // when the bridge read it back
    uint64_t frame;           // running count of pictures written
    uint8_t pixels[kD2RMaxW * kD2RMaxH * 4];
};
struct D2RShared {
    uint32_t magic, layout, size, reserved;
    volatile uint64_t written;   // pictures written so far; the newest is in slot (written - 1) % kD2RSlots
    volatile double heartbeatQpc; // the bridge's last write
    // (layout 2, 2026-12-01) When each new VRChat frame of the left eye reached the bridge (QPC seconds): the video's fps
    // and frame-time graph. The newest is vrFrameQpc[(vrFrames - 1) % kD2RFrameRing].
    volatile uint64_t vrFrames;
    double vrFrameQpc[kD2RFrameRing];
    D2RSlot slot[kD2RSlots];
};
#pragma pack(pop)

// Opens the mapping, creating it when it does not exist yet (whichever process starts first). Null on failure.
inline D2RShared* d2rOpen(HANDLE& map)
{
    const uint64_t bytes = sizeof(D2RShared);
    map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, DWORD(bytes >> 32), DWORD(bytes), D2R_SHARED_NAME);
    if (!map) return nullptr;
    auto* p = static_cast<D2RShared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(D2RShared)));
    if (!p) { CloseHandle(map); map = nullptr; return nullptr; }
    if (p->magic == 0) { p->layout = kD2RLayout; p->size = uint32_t(sizeof(D2RShared)); MemoryBarrier(); p->magic = kD2RMagic; }
    if (p->magic != kD2RMagic || p->layout != kD2RLayout || p->size != uint32_t(sizeof(D2RShared))) {
        UnmapViewOfFile(p); CloseHandle(map); map = nullptr; return nullptr;
    }
    return p;
}
inline void d2rClose(HANDLE& map, D2RShared*& p)
{
    if (p) UnmapViewOfFile(p);
    if (map) CloseHandle(map);
    p = nullptr; map = nullptr;
}
