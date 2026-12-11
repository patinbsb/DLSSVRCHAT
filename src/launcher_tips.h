// Mouse-hover tooltips for DLSSVRCHAT v1 launcher controls.
#pragma once
#include <windows.h>

namespace tips {
inline const wchar_t* const kOriginal =
 L"Shows VRChat's native eye image untouched and restores your SteamVR resolution.\r\n"
 L"Pose jitter and the avatar carrier turn off automatically.";

inline const wchar_t* const kDlss =
 L"Activates NVIDIA DLSS upscaling inside SteamVR's compositor.\r\n"
 L"Requires an NVIDIA RTX GPU, SteamVR, and a D4N1-equipped VRChat avatar with OSC enabled.";

inline const wchar_t* const kScale =
 L"Target upscale factor (default 2.00x).\r\n"
 L"Higher factors render VRChat at a smaller internal resolution for more FPS, then DLSS upscales back to your headset panel.";

inline const wchar_t* const kLower =
 L"Automatically lowers SteamVR's global resolution while VRChat is running in DLSS mode, then restores your exact SteamVR setting when you switch to Original, close VRChat, close DLSSVRCHAT, or uninstall.";

inline const wchar_t* const kInstall =
 L"Installs the 4 compositor hook files into SteamVR's bin/win64 folder and registers the pose-jitter driver under %LOCALAPPDATA%\\DLSSVRCHAT\\.\r\n"
 L"SteamVR must be closed first. Touches zero VRChat files.";

inline const wchar_t* const kRevert =
 L"Cleanly removes all DLSSVRCHAT files from SteamVR, unregisters the driver, and restores SteamVR resolution & settings.\r\n"
 L"SteamVR must be closed first.";

inline const wchar_t* const kIndex80Hz =
 L"Optional (Valve Index only): sets SteamVR preferredRefreshRate to 80 Hz during Install (Revert restores your original rate).\r\n"
 L"Leave unchecked on non-Index headsets (Vive, Bigscreen Beyond, etc.).";

inline const wchar_t* const kStartVr = L"Launches SteamVR via Steam.";
inline const wchar_t* const kAvatarHelp = L"Opens the D4N1 avatar setup instructions.";

inline const wchar_t* const kDlssPreset =
 L"NVIDIA DLSS model preset.\r\n"
 L"+ Auto (Recommended): Transformer M up to 2.3x, Transformer L at 2.4x+.\r\n"
 L"+ E (CNN): Lowest GPU cost if you need extra headroom.";

inline const wchar_t* const kSharpen =
 L"AMD RCAS contrast-adaptive sharpening applied after DLSS (0–100%, default 65%).";

inline const wchar_t* const kFoveate =
 L"Fixed foveation runs DLSS on a centered rectangle of each eye and Catmull-Rom outside.\r\n"
 L"+ 65% (Recommended): cuts lens-edge smudge and saves ~25% DLSS GPU time.";

inline const wchar_t* const kAdaptiveFov =
 L"Automatically adjusts the DLSS foveation rectangle (50%–80% in 5% steps with hysteresis) to help hit your target FPS.";

inline const wchar_t* const kAdaptiveDen =
 L"Automatically adjusts DLSS output density (40%–115% in 5% steps, clamped >= input size) to help hit your target FPS.";

inline const wchar_t* const kAdaptiveFps =
 L"Target frame rate (45–144 fps) used by Adaptive Foveation and Adaptive Density.";

inline const wchar_t* const kSuper =
 L"Renders DLSS above 100% headset resolution (up to 4096 px max). Overrides the resolution lever while active.";

inline const wchar_t* const kVrOverlay =
 L"Adds a DLSSVRCHAT tab to the SteamVR Dashboard so you can toggle DLSS and change quality settings inside VR.";

inline const wchar_t* const kDebugView =
 L"Developer diagnostic tint drawn over the headset image (and recorded video).";

inline const wchar_t* const kDebugTiming =
 L"16 frame-timing tiles above center: green = new VRChat frame, grey = repeated, red = late draw.";

inline const wchar_t* const kLogging =
 L"Writes diagnostic logs (diag-log, lever-log, jitter-driver.log) into %LOCALAPPDATA%\\DLSSVRCHAT\\.\r\n"
 L"Off by default to avoid disk writes; enable when troubleshooting.";

inline const wchar_t* const kAge =
 L"Maximum frame age before falling back to Original (40 ms default; 55 ms holds late frames one extra tick).";

inline const wchar_t* const kRecord =
 L"Records the left eye (jitter-free in DLSS mode) to Videos\\DLSSVRCHAT as a 60 fps H.264 MP4 with live FPS HUD.";

inline const wchar_t* const kRecordBitrate = L"Target bitrate for recorded MP4 clips.";
inline const wchar_t* const kOpenRecordings = L"Opens %USERPROFILE%\\Videos\\DLSSVRCHAT.";
inline const wchar_t* const kCheck = L"Verifies installed SteamVR file hashes and driver registration.";
inline const wchar_t* const kCopyDiag = L"Copies a sanitized hardware, install, and live status summary to the clipboard for bug reports.";
inline const wchar_t* const kDiagnostics = L"Opens %LOCALAPPDATA%\\DLSSVRCHAT\\.";
inline const wchar_t* const kNotices = L"Opens THIRD_PARTY_NOTICES.md (MIT, OpenVR, MinHook, vrupscale, NVIDIA DLSS notices).";
} // namespace tips
