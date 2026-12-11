// Lean pose-jitter controller for DLSSVRCHAT v1 launcher.
// Writes %LOCALAPPDATA%\DLSSVRCHAT\jitter.ini for driver_dlssflow3jitter.dll;
// automatically disables jitter in Original mode, when VRChat is closed, or when
// the SteamVR dashboard is open.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <string>

namespace pose {

inline bool jitterWanted(bool dlssMode, bool vrchatRunning, bool dashboardOpen) {
 return dlssMode && vrchatRunning && !dashboardOpen;
}

inline void writeJitter(const std::wstring& stateFolder, bool enabled, bool requireBridge, int pixelMilliDeg) {
 const std::wstring path = stateFolder + L"\\jitter.ini";
 const std::wstring tmp = path + L".tmp";
 const int milli = std::clamp(pixelMilliDeg, 1, 5000);
 char buf[256]{};
 snprintf(buf, sizeof(buf),
  "[jitter]\r\nenabled=%d\r\npattern=2\r\npixelMilliDeg=%d\r\nboundaryPermille=400\r\nrequireBridge=%d\r\nowner=%lu\r\n",
  enabled ? 1 : 0, milli, requireBridge ? 1 : 0, GetCurrentProcessId());
 HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
 if (h != INVALID_HANDLE_VALUE) {
  DWORD written = 0;
  WriteFile(h, buf, DWORD(strlen(buf)), &written, nullptr);
  CloseHandle(h);
  MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
 }
}

} // namespace pose
