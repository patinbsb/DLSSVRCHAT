// DLSSVRCHAT v1.0 Launcher & SteamVR Dashboard Overlay.
// Integrates exclusively with SteamVR (vrcompositor + vrserver) and standard VRChat OSC.
// Zero VRChat hooks, memory reads, injection, or file modifications.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include "openvr.h"
#include "launcher_status.h"
#include "launcher_fps.h"
#include "launcher_jitter.h"
#include "launcher_enabled.h"
#include "launcher_record.h"
#include "build_defaults.h"
#include "gpu_preflight.h"
#include "vr_overlay.h"
#include "launcher_tips.h"

namespace fs = std::filesystem;

// ---- Theme palette (Dark Navy / Electric Blue / Crisp White) ----
constexpr COLORREF kBgMain       = RGB(12, 15, 21);
constexpr COLORREF kBgHeader     = RGB(18, 24, 36);
constexpr COLORREF kBgCard       = RGB(22, 29, 42);
constexpr COLORREF kBgBtn        = RGB(26, 36, 54);
constexpr COLORREF kBgBtnPressed = RGB(36, 52, 78);
constexpr COLORREF kBgBtnDis     = RGB(18, 22, 30);
constexpr COLORREF kBgCatOpen    = RGB(20, 36, 62);
constexpr COLORREF kBgCatClosed  = RGB(17, 25, 40);
constexpr COLORREF kBlueAccent   = RGB(37, 132, 255);
constexpr COLORREF kBlueActive   = RGB(28, 114, 236);
constexpr COLORREF kBlueBorder   = RGB(88, 166, 255);
constexpr COLORREF kBorderSubtle = RGB(52, 74, 108);
constexpr COLORREF kBorderDis    = RGB(36, 44, 56);
constexpr COLORREF kTextWhite    = RGB(245, 248, 255);
constexpr COLORREF kTextMuted    = RGB(186, 204, 230);
constexpr COLORREF kTextBlue     = RGB(115, 188, 255);
constexpr COLORREF kTextWarn     = RGB(250, 198, 102);
constexpr COLORREF kTextDisabled = RGB(118, 130, 148);

HBRUSH brBgMain = nullptr, brBgHeader = nullptr, brBgCard = nullptr;
HFONT fontTitle = nullptr, fontBold = nullptr, fontRegular = nullptr, fontSmall = nullptr;
std::set<HWND> mutedStatics, blueStatics, warnStatics;
std::map<HWND, bool> ownerChecks;

void setCheckState(HWND h, bool on) {
 if (!h) return;
 ownerChecks[h] = on;
 InvalidateRect(h, nullptr, TRUE);
}
bool getCheckState(HWND h) {
 auto it = ownerChecks.find(h);
 return it != ownerChecks.end() && it->second;
}
bool toggleCheckState(HWND h) {
 const bool next = !getCheckState(h);
 setCheckState(h, next);
 return next;
}

constexpr int kHeaderHeight = 192;
constexpr int kClientWidth = 720, kClientHeight = 760;
constexpr int kCatBaseId = 600;

UINT g_dpi = 96;
int S(int px) { return MulDiv(px, int(g_dpi), 96); }
UINT windowDpi(HWND w) {
 if (HMODULE u = GetModuleHandleW(L"user32.dll")) {
  if (w) {
   using FnW = UINT(WINAPI*)(HWND);
   if (auto fn = reinterpret_cast<FnW>(GetProcAddress(u, "GetDpiForWindow"))) return fn(w);
  }
  using FnS = UINT(WINAPI*)();
  if (auto fn = reinterpret_cast<FnS>(GetProcAddress(u, "GetDpiForSystem"))) return fn();
 }
 return 96;
}
BOOL adjustRectForDpi(RECT* rc, DWORD style, BOOL menu, DWORD exStyle, UINT dpi) {
 if (HMODULE u = GetModuleHandleW(L"user32.dll")) {
  using FnA = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
  if (auto fn = reinterpret_cast<FnA>(GetProcAddress(u, "AdjustWindowRectExForDpi"))) return fn(rc, style, menu, exStyle, dpi);
 }
 return AdjustWindowRectEx(rc, style, menu, exStyle);
}
HFONT makeFont(int px, int weight) {
 return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}
void recreateFonts() {
 HFONT ot = fontTitle, ob = fontBold, or_ = fontRegular, os = fontSmall;
 fontTitle = makeFont(20, FW_BOLD);
 fontBold = makeFont(15, FW_SEMIBOLD);
 fontRegular = makeFont(14, FW_NORMAL);
 fontSmall = makeFont(13, FW_NORMAL);
 if (ot) DeleteObject(ot); if (ob) DeleteObject(ob); if (or_) DeleteObject(or_); if (os) DeleteObject(os);
}

struct HeaderCtrl { HWND h = nullptr; int x = 0, y = 0, w = 0, hgt = 0; HFONT* font = nullptr; };
std::vector<HeaderCtrl> headerCtrls;

HWND window = nullptr, scrollPane = nullptr, headerStatus = nullptr;
HWND radios[2]{}, scaleSlider = nullptr, scaleLabel = nullptr, lowerCheck = nullptr;
HWND setupLabel = nullptr, statusLabel = nullptr, safeModeLabel = nullptr, clearSafeBtn = nullptr, index80Check = nullptr;
HWND presetCombo = nullptr, sharpenSlider = nullptr, sharpenLabel = nullptr, foveateCombo = nullptr;
HWND adaptFovCheck = nullptr, adaptDenCheck = nullptr, adaptFpsSlider = nullptr, adaptFpsLabel = nullptr;
HWND superCombo = nullptr, vrOverlayCheck = nullptr;
HWND dbgView = nullptr, dbgTiming = nullptr, loggingCheck = nullptr, ageButton = nullptr;
HWND recordButton = nullptr, recordBitrate = nullptr, recordLabel = nullptr;

HANDLE setupProcess = nullptr;
std::wstring root, stateFolder, setupMessage = L"Checking SteamVR installation...";
std::wstring liveMessage = L"Waiting for SteamVR compositor status.", fpsMessage, gpuMessage, bridgeState, commandMessage;
preflight::GpuInfo gpuInfo;

int selectedMode = 0; // 0 Original, 2 DLSS
int scaleIndex = 4;   // 2.00x default
bool lowerResolution = true;
int sharpenStrength = 65;
int foveateChoice = 2; // 0=Off(0), 1=60%, 2=65%, 3=70%
constexpr int kFoveateVals[4] = {0, 60, 65, 70};
constexpr const wchar_t* kFoveateNames[4] = {L"Off (Full-screen DLSS)", L"60% (More FPS)", L"65% (Recommended)", L"70% (Wider DLSS)"};
bool adaptiveFoveate = false, adaptiveDensity = false;
int adaptiveTargetFps = 80;
int presetChoice = 0;
constexpr int kPresetValues[6] = {0, 11, 13, 12, 10, 5};
constexpr const wchar_t* kPresetNames[6] = {L"Auto (M; L from 2.4x)", L"K (Transformer)", L"M (Transformer 2)", L"L (Transformer 2)", L"J (Transformer)", L"E (CNN Fastest)"};
int superChoice = 0;
constexpr double kSuperFactor[3] = {1.0, 1.22, 1.5};
constexpr const wchar_t* kSuperNames[3] = {L"Off", L"1.22x per axis (SteamVR 150% pixels)", L"1.50x per axis (225% pixels)"};
bool vrOverlayEnabled = true;
bool loggingEnabled = false;
int ageLimitMs = 40;
bool index80HzOnInstall = false;
bool leverUnlatch = false, vrchatRunning = false, dashboardOpen = false, avatarVerifiedNow = false;
bool jitterWritten = false; int jitterMilli = 0;
double hudFps = 0, hudHz = 0;

vr::IVRSystem* vrSystem = nullptr;
fps::ForkChannel fork;
fps::ResolutionControl resolution;
fps::FrameTimer frameTimer;
d3enabled::Rule enabledRule;
vrov::DashboardOverlay vrOverlay;
rec::Recorder recorder;
std::wstring recordMessage = L"Records the left eye (jitter-free in DLSS mode) to Videos\\DLSSVRCHAT as a 60 fps MP4.";

struct CompositorGpu {
 gputime::Reader reader; bool opened = false, tried = false; gputime::Snapshot last; double msPerSecond = -1;
 void poll() {
  if (!tried) { tried = true; opened = reader.open(); }
  if (!opened) return;
  auto now = reader.take(); if (!now.valid) return;
  if (!last.valid) { last = now; return; }
  if (now.atMs - last.atMs < 2000) return;
  auto u = gputime::use(last, now, gputime::processIds(L"vrcompositor.exe"));
  msPerSecond = u.valid ? u.main : -1;
  last = now;
 }
} compositorGpu;

std::wstring readUtf8(const fs::path& path) {
 std::ifstream f(path, std::ios::binary);
 std::string s((std::istreambuf_iterator<char>(f)), {});
 if (s.empty()) return L"";
 int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
 std::wstring out(n, 0);
 MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
 return out;
}
std::wstring fromUtf8(const std::string& s) {
 if (s.empty()) return L"";
 int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
 std::wstring w(n, 0);
 MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
 return w;
}
std::wstring toLowerW(std::wstring s) { for (auto& ch : s) ch = wchar_t(towlower(ch)); return s; }
std::wstring quoted(const std::wstring& value) {
 std::wstring s = L"\""; unsigned slash = 0;
 for (wchar_t c : value) {
  if (c == L'\\') { slash++; continue; }
  if (c == L'"') { s.append(slash * 2 + 1, L'\\'); s += c; }
  else { s.append(slash, L'\\'); s += c; }
  slash = 0;
 }
 s.append(slash * 2, L'\\'); s += L'"'; return s;
}

struct ProcState { bool vrchat = false, vrserver = false, vrcompositor = false; };
ProcState runningProcesses() {
 ProcState out;
 HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
 if (snap == INVALID_HANDLE_VALUE) return out;
 PROCESSENTRY32W p{}; p.dwSize = sizeof(p);
 if (Process32FirstW(snap, &p)) do {
  if (_wcsicmp(p.szExeFile, L"VRChat.exe") == 0) out.vrchat = true;
  else if (_wcsicmp(p.szExeFile, L"vrserver.exe") == 0) out.vrserver = true;
  else if (_wcsicmp(p.szExeFile, L"vrcompositor.exe") == 0) out.vrcompositor = true;
 } while (Process32NextW(snap, &p));
 CloseHandle(snap);
 return out;
}

bool writeIni(const wchar_t* key, const wchar_t* value) {
 return WritePrivateProfileStringW(L"DLSSFLOW3", key, value, (stateFolder + L"\\control.ini").c_str()) != 0;
}

// OSC 1.0 to VRChat (UDP 9000): send DLSSVRCHATEnabled (primary v1) + DLSSFLOW3Enabled (legacy avatar compatibility).
void sendOscBool(const char* parameter, bool value) {
 static SOCKET sock = INVALID_SOCKET;
 if (sock == INVALID_SOCKET) {
  WSADATA data; WSAStartup(MAKEWORD(2, 2), &data);
  sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (sock == INVALID_SOCKET) return;
 }
 std::string message = std::string("/avatar/parameters/") + parameter;
 message.resize((message.size() / 4 + 1) * 4, '\0');
 message += std::string(",") + (value ? 'T' : 'F') + std::string("\0\0", 2);
 sockaddr_in to{}; to.sin_family = AF_INET; to.sin_port = htons(9000);
 inet_pton(AF_INET, "127.0.0.1", &to.sin_addr);
 sendto(sock, message.data(), int(message.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
}
void sendEnabled(bool on) {
 sendOscBool("DLSSVRCHATEnabled", on);
 sendOscBool("DLSSFLOW3Enabled", on);
 enabledRule.sent(GetTickCount64());
 resolution.lastEnabledAt = GetTickCount64();
}

// ---- Setting mutators (shared by Desktop UI and SteamVR Dashboard Overlay) ----
void setMode(int value, bool send = true) {
 value = value == 2 ? 2 : 0;
 const bool changed = value != selectedMode;
 if (changed) leverUnlatch = true;
 selectedMode = value;
 writeIni(L"mode", std::to_wstring(value).c_str());
 for (int i = 0; i < 2; ++i) if (radios[i]) InvalidateRect(radios[i], nullptr, TRUE);
 if (send && changed) sendEnabled(value == 2);
}
std::wstring scaleText() {
 auto t = d2res::targetNative(scaleIndex, resolution.panelW, resolution.panelH);
 wchar_t text[200]{};
 swprintf(text, 200, L"Resolution / Upscale %.2fx  —  VRChat %dx%d per eye -> DLSS %dx%d",
  d2res::kRatio[scaleIndex], t.eyeW, t.eyeH, resolution.panelW, resolution.panelH);
 return text;
}
void setScale(int index, bool write = true) {
 if (write) leverUnlatch = true;
 scaleIndex = std::clamp(index, 0, 7);
 if (write) writeIni(L"scale", std::to_wstring(scaleIndex).c_str());
 if (scaleSlider) SendMessageW(scaleSlider, TBM_SETPOS, TRUE, scaleIndex);
 if (scaleLabel) SetWindowTextW(scaleLabel, scaleText().c_str());
}
void setLowerRes(bool on, bool write = true) {
 if (write) leverUnlatch = true;
 lowerResolution = on;
 if (write) writeIni(L"lowerResolution", on ? L"1" : L"0");
 setCheckState(lowerCheck, on);
}
void setSharpen(int percent, bool write = true) {
 sharpenStrength = std::clamp(percent, 0, 100);
 const auto val = std::to_wstring(sharpenStrength);
 if (write) writeIni(L"sharpen", val.c_str());
 if (sharpenSlider) SendMessageW(sharpenSlider, TBM_SETPOS, TRUE, sharpenStrength);
 if (sharpenLabel) SetWindowTextW(sharpenLabel, (L"Sharpening (RCAS): " + val + L"%").c_str());
}
void setFoveateVal(int pct, bool write = true) {
 int idx = 2;
 for (int i = 0; i < 4; ++i) if (kFoveateVals[i] == pct) { idx = i; break; }
 foveateChoice = idx;
 if (write) writeIni(L"foveate", std::to_wstring(kFoveateVals[idx]).c_str());
 if (foveateCombo) SendMessageW(foveateCombo, CB_SETCURSEL, idx, 0);
}
void syncAdaptiveSliderEnable() {
 const BOOL en = (adaptiveFoveate || adaptiveDensity) ? TRUE : FALSE;
 if (adaptFpsLabel) { EnableWindow(adaptFpsLabel, en); InvalidateRect(adaptFpsLabel, nullptr, TRUE); }
 if (adaptFpsSlider) { EnableWindow(adaptFpsSlider, en); InvalidateRect(adaptFpsSlider, nullptr, TRUE); }
}
void setAdaptiveFov(bool on, bool write = true) {
 adaptiveFoveate = on;
 if (write) writeIni(L"adaptiveFoveate", on ? L"1" : L"0");
 setCheckState(adaptFovCheck, on);
 syncAdaptiveSliderEnable();
}
void setAdaptiveDen(bool on, bool write = true) {
 adaptiveDensity = on;
 if (write) writeIni(L"adaptiveDensity", on ? L"1" : L"0");
 setCheckState(adaptDenCheck, on);
 syncAdaptiveSliderEnable();
}
void setAdaptiveFps(int fpsVal, bool write = true) {
 adaptiveTargetFps = std::clamp(fpsVal, 45, 144);
 const auto v = std::to_wstring(adaptiveTargetFps);
 if (write) writeIni(L"adaptiveTargetFps", v.c_str());
 if (adaptFpsSlider) SendMessageW(adaptFpsSlider, TBM_SETPOS, TRUE, adaptiveTargetFps);
 if (adaptFpsLabel) SetWindowTextW(adaptFpsLabel, (L"Adaptive FPS target: " + v + L" fps").c_str());
}
void setPreset(int index, bool write = true) {
 presetChoice = std::clamp(index, 0, 5);
 if (write) {
  writeIni(L"dlssPreset", std::to_wstring(kPresetValues[presetChoice]).c_str());
  writeIni(L"presetChoice", std::to_wstring(presetChoice).c_str());
 }
 if (presetCombo) SendMessageW(presetCombo, CB_SETCURSEL, presetChoice, 0);
}
void setSuper(int index, bool write = true) {
 superChoice = std::clamp(index, 0, 2);
 if (write) { leverUnlatch = true; writeIni(L"supersample", std::to_wstring(superChoice).c_str()); }
 if (superCombo) SendMessageW(superCombo, CB_SETCURSEL, superChoice, 0);
}
void setVrOverlay(bool on, bool write = true) {
 vrOverlayEnabled = on;
 vrOverlay.enabled = on;
 if (!on) vrOverlay.shutdown();
 if (write) writeIni(L"vrOverlay", on ? L"1" : L"0");
 setCheckState(vrOverlayCheck, on);
}
void setLogging(bool on, bool write = true) {
 loggingEnabled = on;
 resolution.logging = on;
 if (write) writeIni(L"logging", on ? L"1" : L"0");
 setCheckState(loggingCheck, on);
}
void setAgeLimit(int value, bool write = true) {
 ageLimitMs = value == 55 ? 55 : 40;
 if (write) writeIni(L"presentAgeMs", std::to_wstring(ageLimitMs).c_str());
 if (ageButton) {
  SetWindowTextW(ageButton, ageLimitMs == 40 ? L"Age limit: 40 ms (click: 55)" : L"Age limit: 55 ms (click: 40)");
  InvalidateRect(ageButton, nullptr, TRUE);
 }
}

int fallbackMilliDeg() {
 const double baseMilli = 72.9 * double(d2res::kNativeW) / double(std::max(1, resolution.panelW));
 if (!lowerResolution || !resolution.lowered || resolution.superApplied || superChoice > 0) return int(std::lround(baseMilli));
 if (resolution.observedW > 0 && resolution.nativeW > 0) {
  const double actual = std::clamp(double(resolution.nativeW) / double(resolution.observedW), 1.0, 3.5);
  return int(std::lround(baseMilli * actual));
 }
 return int(std::lround(baseMilli * d2res::kRatio[scaleIndex]));
}

void disconnectVr() {
 vrOverlay.shutdown();
 if (!vrSystem) return;
 vr::VR_Shutdown();
 vrSystem = nullptr;
 fork.close();
 dashboardOpen = false;
}
void connectVr() {
 static ULONGLONG tried = 0;
 const auto now = GetTickCount64();
 if (vrSystem || now - tried <= 3000) return;
 if (!runningProcesses().vrserver) return;
 tried = now;
 vr::EVRInitError err = vr::VRInitError_None;
 vrSystem = vr::VR_Init(&err, vr::VRApplication_Overlay);
 if (err != vr::VRInitError_None) { vrSystem = nullptr; return; }
 if (vrOverlayEnabled) vrOverlay.init();
}
void dashboardPoll() {
 if (!vrSystem) { dashboardOpen = false; return; }
 vr::VREvent_t e{};
 while (vrSystem->PollNextEvent(&e, sizeof e)) {
  if (e.eventType == vr::VREvent_Quit) { disconnectVr(); return; }
  if (e.eventType == vr::VREvent_DashboardActivated) dashboardOpen = true;
  else if (e.eventType == vr::VREvent_DashboardDeactivated) dashboardOpen = false;
 }
 if (auto* ov = vr::VROverlay()) dashboardOpen = ov->IsDashboardVisible();
}
void jitterTick(bool vrchat) {
 const int milli = fallbackMilliDeg();
 const bool want = pose::jitterWanted(selectedMode == 2, vrchat, dashboardOpen);
 if (want != jitterWritten || (want && jitterMilli != milli)) {
  pose::writeJitter(stateFolder, want, true, milli);
  jitterWritten = want; jitterMilli = milli;
 }
}

// ---- Setup actions with pre-flight safety guards ----
void runSetup(const wchar_t* action) {
 if (setupProcess) { MessageBoxW(window, L"A setup action is already running.", L"DLSSVRCHAT", MB_OK | MB_ICONINFORMATION); return; }
 const bool isInstall = _wcsicmp(action, L"Install") == 0;
 const bool isRevert = _wcsicmp(action, L"Revert") == 0;
 if (isInstall) {
  if (preflight::isTempPath(root)) {
   MessageBoxW(window,
    L"DLSSVRCHAT appears to be running from a temporary archive folder.\n\n"
    L"Please extract the ZIP to a normal folder (for example C:\\Tools\\DLSSVRCHAT\\) before installing.",
    L"DLSSVRCHAT — Extract First", MB_OK | MB_ICONWARNING);
   return;
  }
  if (gpuInfo.found && !gpuInfo.isRtx) {
   std::wstring msg = L"Detected GPU: " + gpuInfo.name +
    L"\n\nDLSSVRCHAT requires an NVIDIA GeForce RTX 20-series or newer GPU for NVIDIA DLSS.\n"
    L"Installation is blocked to protect your SteamVR setup.";
   MessageBoxW(window, msg.c_str(), L"DLSSVRCHAT — Unsupported GPU", MB_OK | MB_ICONERROR);
   return;
  }
 }
 if (isInstall || isRevert) {
  const auto p = runningProcesses();
  if (p.vrserver || p.vrcompositor || p.vrchat) {
   MessageBoxW(window,
    L"Please close SteamVR and VRChat completely before installing or uninstalling.\nNo files were changed.",
    L"DLSSVRCHAT — Close SteamVR First", MB_OK | MB_ICONWARNING);
   return;
  }
 }
 std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File " + quoted(root + L"\\setup.ps1") + L" -Action " + action;
 if (isInstall) args += index80HzOnInstall ? L" -RefreshRate 80" : L" -RefreshRate 0";
 SHELLEXECUTEINFOW info{}; info.cbSize = sizeof(info); info.fMask = SEE_MASK_NOCLOSEPROCESS; info.hwnd = window;
 info.lpVerb = (_wcsicmp(action, L"Status") == 0 || _wcsicmp(action, L"RestoreResolution") == 0) ? L"open" : L"runas";
 info.lpFile = L"powershell.exe"; info.lpParameters = args.c_str(); info.lpDirectory = root.c_str(); info.nShow = SW_HIDE;
 if (ShellExecuteExW(&info)) {
  setupProcess = info.hProcess;
  setupMessage = isInstall ? L"Installing into SteamVR..." : (isRevert ? L"Uninstalling / reverting SteamVR..." : L"Checking SteamVR status...");
 } else {
  setupMessage = L"Setup cancelled or administrator prompt declined. No files were changed.";
 }
}

// ---- Left-eye video recording (Dev/Debug) ----
int recordMbps() {
 int v = int(GetPrivateProfileIntW(L"DLSSFLOW3", L"recordBitrate", 10, (stateFolder + L"\\control.ini").c_str()));
 for (int b : rec::kBitrates) if (b == v) return v;
 return 10;
}
void recordFlag(bool on) { writeIni(L"record", on ? L"1" : L"0"); writeIni(L"recordHeight", L"1080"); }
void recordToggle() {
 if (recorder.running()) {
  recorder.stop(); recordFlag(false);
  auto failure = recorder.failure();
  recordMessage = failure.empty() ? L"Saved " + recorder.path() + L" (" + recorder.summary() + L")" : L"Recording failed: " + failure;
 } else {
  recordFlag(true);
  recorder.start(selectedMode == 2, recordMbps());
  recordMessage = L"Recording: " + recorder.path();
 }
 if (recordButton) { SetWindowTextW(recordButton, recorder.running() ? L"Stop recording" : L"Record video"); InvalidateRect(recordButton, nullptr, TRUE); }
 if (recordLabel) SetWindowTextW(recordLabel, recordMessage.c_str());
}
rec::HudInfo hudInfo(const std::wstring& state, bool fresh) {
 rec::HudInfo info; auto& lines = info.lines; wchar_t t[200]{}; info.hz = hudHz;
 const bool dlss = selectedMode == 2 && fresh && _wtoi(field(state, L"mode").c_str()) == 2;
 std::wstring stream;
 if (fresh) for (auto& one : liveStreams(state)) if (field(one, L"eye") == L"0") { stream = one; break; }
 if (dlss) {
  int preset = _wtoi(field(stream, L"preset").c_str());
  std::wstring letter = preset >= 1 && preset <= 26 ? std::wstring(1, wchar_t(L'A' + preset - 1)) : L"auto";
  lines.push_back(L"DLSSVRCHAT ON   model " + letter + (sharpenStrength ? L"   sharpen " + std::to_wstring(sharpenStrength) + L"%" : L""));
 } else {
  lines.push_back(L"DLSSVRCHAT OFF  (Native VRChat)");
 }
 int iw = _wtoi(field(stream, L"inputWidth").c_str()), ih = _wtoi(field(stream, L"inputHeight").c_str());
 int pw = _wtoi(field(stream, L"proxyWidth").c_str()), ph = _wtoi(field(stream, L"proxyHeight").c_str());
 if (dlss && iw > 0 && ih > 0 && pw > 0 && ph > 0) {
  swprintf(t, 200, L"Upscale %.2fx   %dx%d -> %dx%d", double(ph) / ih, iw, ih, pw, ph);
  lines.push_back(t);
 }
 for (const auto& f : frameTimer.recent) info.fallbackFrames.push_back(f.at);
 return info;
}

void copyDiagnosticsToClipboard() {
 std::wostringstream ss;
 ss << L"DLSSVRCHAT v1.0 Diagnostics\r\n"
    << L"GPU: " << (gpuInfo.found ? gpuInfo.name : L"Unknown") << (gpuInfo.isRtx ? L" (RTX)" : L" (Non-RTX)") << L"\r\n"
    << L"Mode: " << (selectedMode == 2 ? L"DLSS" : L"Original") << L" | Scale: " << d2res::kRatio[scaleIndex] << L"x"
    << L" | Sharpen: " << sharpenStrength << L"% | Foveate: " << kFoveateVals[foveateChoice] << L"%\r\n"
    << L"Safe Mode: " << (preflight::isSafeModeActive(stateFolder) ? L"YES" : L"No") << L"\r\n"
    << L"Setup: " << setupMessage << L"\r\n"
    << L"Live: " << liveMessage << L"\r\n";
 const std::wstring text = ss.str();
 if (OpenClipboard(window)) {
  EmptyClipboard();
  HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
  if (mem) {
   memcpy(GlobalLock(mem), text.c_str(), (text.size() + 1) * sizeof(wchar_t));
   GlobalUnlock(mem);
   SetClipboardData(CF_UNICODETEXT, mem);
  }
  CloseClipboard();
  commandMessage = L"Diagnostics summary copied to clipboard.";
 }
}

// ---- VR Overlay action handler ----
void handleOverlayAction(vrov::Action act) {
 using A = vrov::Action;
 switch (act) {
 case A::ModeOriginal: setMode(0); break;
 case A::ModeDlss: setMode(2); break;
 case A::ScaleDown: setScale(scaleIndex - 1); break;
 case A::ScaleUp: setScale(scaleIndex + 1); break;
 case A::ToggleLowerRes: setLowerRes(!lowerResolution); break;
 case A::SharpenDown: setSharpen(sharpenStrength - 5); break;
 case A::SharpenUp: setSharpen(sharpenStrength + 5); break;
 case A::SharpenPreset0: setSharpen(0); break;
 case A::SharpenPreset65: setSharpen(65); break;
 case A::SharpenPreset100: setSharpen(100); break;
 case A::FoveateOff: setFoveateVal(0); break;
 case A::Foveate60: setFoveateVal(60); break;
 case A::Foveate65: setFoveateVal(65); break;
 case A::Foveate70: setFoveateVal(70); break;
 case A::ToggleAdaptiveFov: setAdaptiveFov(!adaptiveFoveate); break;
 case A::ToggleAdaptiveDen: setAdaptiveDen(!adaptiveDensity); break;
 case A::AdaptiveFpsDown: setAdaptiveFps(adaptiveTargetFps - 5); break;
 case A::AdaptiveFpsUp: setAdaptiveFps(adaptiveTargetFps + 5); break;
 case A::PresetAuto: setPreset(0); break;
 case A::PresetM: setPreset(2); break;
 case A::PresetL: setPreset(3); break;
 case A::PresetK: setPreset(1); break;
 case A::PresetE: setPreset(5); break;
 case A::RestoreResolution:
  if (vrSystem) { resolution.restore(fork); commandMessage = resolution.note; }
  break;
 default: break;
 }
}

vrov::State buildOverlayState() {
 vrov::State s;
 s.mode = selectedMode;
 s.scaleIndex = scaleIndex;
 s.panelW = resolution.panelW;
 s.panelH = resolution.panelH;
 s.lowerRes = lowerResolution;
 s.sharpen = sharpenStrength;
 s.foveate = kFoveateVals[foveateChoice];
 s.adaptiveFoveate = adaptiveFoveate;
 s.adaptiveDensity = adaptiveDensity;
 s.adaptiveTargetFps = adaptiveTargetFps;
 s.presetChoice = presetChoice;
 s.avatarVerified = avatarVerifiedNow;
 s.vrchatRunning = vrchatRunning;
 s.fps = hudFps;
 s.hz = hudHz;
 if (preflight::isSafeModeActive(stateFolder)) s.statusLine = L"SAFE MODE ACTIVE — open Desktop app to clear or revert";
 else if (!commandMessage.empty()) s.statusLine = commandMessage;
 return s;
}

// ---- Collapsible sections & scroll pane ----
struct SectionChild { HWND h; int x, y, w, hgt; HFONT* font = nullptr; bool isCombo = false; };
struct Section { std::wstring title; HWND headerBtn = nullptr; bool open = false; int contentHeight = 0; std::vector<SectionChild> children; };
std::vector<Section> sections;
int scrollPos = 0, scrollContentHeight = 600;

void updateScrollBar() {
 if (!scrollPane) return;
 RECT rc; GetClientRect(scrollPane, &rc);
 const int viewH = std::max(1, int(rc.bottom));
 const int maxPos = std::max(0, scrollContentHeight - viewH);
 if (scrollPos > maxPos) scrollPos = maxPos;
 SCROLLINFO si{}; si.cbSize = sizeof(si); si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
 si.nMin = 0; si.nMax = std::max(0, scrollContentHeight - 1); si.nPage = UINT(viewH); si.nPos = scrollPos;
 SetScrollInfo(scrollPane, SB_VERT, &si, TRUE);
}
void reflowLayout() {
 if (!scrollPane) return;
 int y = S(10);
 const int mX = S(16), hdrW = S(kClientWidth - 52), hdrH = S(34);
 for (auto& sec : sections) {
  SetWindowPos(sec.headerBtn, nullptr, mX, y - scrollPos, hdrW, hdrH, SWP_NOZORDER | SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOCOPYBITS);
  y += hdrH + S(6);
  if (sec.open) {
   for (auto& c : sec.children) {
    SetWindowPos(c.h, nullptr, S(c.x), y + S(c.y) - scrollPos, S(c.w), c.isCombo ? S(220) : S(c.hgt), SWP_NOZORDER | SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOCOPYBITS);
   }
   y += S(sec.contentHeight) + S(10);
  } else {
   for (auto& c : sec.children) ShowWindow(c.h, SW_HIDE);
   y += S(4);
  }
 }
 scrollContentHeight = std::max(1, y + S(12));
 updateScrollBar();
 RedrawWindow(scrollPane, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}
void scrollTo(int pos) {
 if (!scrollPane) return;
 RECT rc; GetClientRect(scrollPane, &rc);
 const int maxPos = std::max(0, scrollContentHeight - std::max(1, int(rc.bottom)));
 const int clamped = std::clamp(pos, 0, maxPos);
 if (clamped == scrollPos) return;
 scrollPos = clamped;
 reflowLayout();
}
void scrollWheel(WPARAM wp) {
 const int delta = GET_WHEEL_DELTA_WPARAM(wp);
 scrollTo(scrollPos - (delta * S(48)) / WHEEL_DELTA);
}
LRESULT CALLBACK comboWheelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
 auto orig = reinterpret_cast<WNDPROC>(GetPropW(hwnd, L"D3OrigProc"));
 if (msg == WM_MOUSEWHEEL) {
  wchar_t cls[32]{}; GetClassNameW(hwnd, cls, 32);
  if (_wcsicmp(cls, L"ComboBox") != 0 || SendMessageW(hwnd, CB_GETDROPPEDSTATE, 0, 0) == 0) { scrollWheel(wp); return 0; }
 }
 if (msg == WM_NCDESTROY) RemovePropW(hwnd, L"D3OrigProc");
 return orig ? CallWindowProcW(orig, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}
void installWheelHook(HWND c) {
 if (!c) return;
 auto orig = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(c, GWLP_WNDPROC, LONG_PTR(comboWheelProc)));
 SetPropW(c, L"D3OrigProc", HANDLE(orig));
}

void updateTick() {
 if (setupProcess) {
  DWORD code = STILL_ACTIVE;
  if (GetExitCodeProcess(setupProcess, &code) && code != STILL_ACTIVE) {
   CloseHandle(setupProcess); setupProcess = nullptr;
   auto result = readUtf8(fs::path(stateFolder) / L"setup-result.json");
   setupMessage = field(result, L"message");
   if (setupMessage.empty()) setupMessage = L"Setup finished; check status.";
  }
 }
 const bool safeMode = preflight::isSafeModeActive(stateFolder);
 if (safeModeLabel) {
  std::wstring sm = safeMode ? L"SAFE MODE: SteamVR compositor restarted unexpectedly twice. Hooks paused (pure passthrough). Click Clear Safe Mode or Uninstall." : L"";
  static std::wstring lastSm;
  if (sm != lastSm) { lastSm = sm; SetWindowTextW(safeModeLabel, sm.c_str()); }
 }
 if (clearSafeBtn) EnableWindow(clearSafeBtn, safeMode ? TRUE : FALSE);

 static WIN32_FILE_ATTRIBUTE_DATA s_attr{}; static bool s_haveAttr = false; static std::wstring s_cached;
 const fs::path statusPath = fs::path(stateFolder) / L"status.json";
 WIN32_FILE_ATTRIBUTE_DATA attr{};
 if (GetFileAttributesExW(statusPath.c_str(), GetFileExInfoStandard, &attr)) {
  const bool same = s_haveAttr && attr.ftLastWriteTime.dwLowDateTime == s_attr.ftLastWriteTime.dwLowDateTime &&
   attr.ftLastWriteTime.dwHighDateTime == s_attr.ftLastWriteTime.dwHighDateTime && attr.nFileSizeLow == s_attr.nFileSizeLow;
  if (!same) {
   std::wstring next = readUtf8(statusPath);
   if (!next.empty()) { s_cached = std::move(next); s_attr = attr; s_haveAttr = true; }
  }
 } else { s_haveAttr = false; s_cached.clear(); }

 const std::wstring& state = s_cached;
 auto tick = field(state, L"tick");
 ULONGLONG at = tick.empty() ? 0 : _wcstoui64(tick.c_str(), nullptr, 10);
 const auto now = GetTickCount64();
 const bool fresh = at && now >= at && now - at <= 4000;
 bridgeState = state;

 if (!fresh) liveMessage = L"SteamVR compositor idle (start SteamVR after installing).";
 else {
  liveMessage = field(state, L"message");
  auto left = field(state, L"leftState"), right = field(state, L"rightState");
  auto evals = field(state, L"ngxEvaluations");
  if (!left.empty() && !right.empty()) liveMessage += L"\r\nEyes: Left " + left + L" | Right " + right + L"  (DLSS frames: " + evals + L")";
 }

 const auto procs = runningProcesses();
 vrchatRunning = procs.vrchat;
 if (vrSystem && !procs.vrserver) disconnectVr();
 if (vrSystem) {
  const int prevW = resolution.panelW, prevH = resolution.panelH;
  resolution.detectPanelSize(vrSystem, vr::VRSettings());
  if ((resolution.panelW != prevW || resolution.panelH != prevH) && scaleLabel) SetWindowTextW(scaleLabel, scaleText().c_str());
 }

 LeverEye eyeInfo;
 if (fresh) eyeInfo = leverEye(state);
 avatarVerifiedNow = fresh && eyeInfo.verified;
 compositorGpu.poll();

 std::vector<fps::Sample> recent;
 if (vrSystem) recent = frameTimer.poll();

 const bool wanted = selectedMode == 2;
 auto send = enabledRule.tick(now, vrchatRunning, selectedMode == 2, wanted, avatarVerifiedNow);
 if (send != d3enabled::Send::None) sendEnabled(send == d3enabled::Send::On);

 const bool superOn = superChoice > 0 && selectedMode == 2;
 resolution.superFactor = superOn ? kSuperFactor[superChoice] : 1.0;
 {
  static int written = -2;
  if (written != int(superOn)) { written = int(superOn); writeIni(L"supersampling", superOn ? L"1" : L"0"); }
 }
 const bool wantLever = vrSystem && vrchatRunning && lowerResolution && !superOn && selectedMode == 2;
 if (leverUnlatch) { leverUnlatch = false; resolution.lever.unlatch(); }
 resolution.statusAgeMs = eyeInfo.statusAgeMs; resolution.carrierFrac = eyeInfo.carrierFrac;
 resolution.tick(wantLever, scaleIndex, eyeInfo.w, eyeInfo.h, eyeInfo.verified, fork);

 if (vrSystem) {
  auto sum = fps::summarize(frameTimer.recent);
  if (sum.frames) {
   wchar_t text[200]{}, comp[64] = L"-";
   if (compositorGpu.msPerSecond >= 0) swprintf(comp, 64, L"%.0f ms/s", compositorGpu.msPerSecond);
   swprintf(text, 200, L"GPU: VRChat %.1f ms | Compositor %.1f ms (bridge %ls) | Reproj %.0f%%", sum.app, sum.compositor, comp, 100.0 * sum.reprojected);
   gpuMessage = text;
  }
  hudFps = (vrchatRunning && now - frameTimer.newAt <= 1000) ? fps::frameRate(frameTimer.recent, 2.0) : 0;
  vr::ETrackedPropertyError e2 = vr::TrackedProp_Success;
  const float hz = vrSystem->GetFloatTrackedDeviceProperty(vr::k_unTrackedDeviceIndex_Hmd, vr::Prop_DisplayFrequency_Float, &e2);
  hudHz = e2 == vr::TrackedProp_Success ? hz : 0;
  if (vrchatRunning && hudFps > 1.0) {
   wchar_t text[160]{};
   swprintf(text, 160, L"VRChat %.0f fps @ %.0f Hz", hudFps, hudHz > 10 ? hudHz : 80.0);
   fpsMessage = text;
  } else fpsMessage.clear();
 } else { fpsMessage.clear(); gpuMessage.clear(); hudFps = 0; }

 if (!resolution.note.empty()) liveMessage += L"\r\n" + resolution.note;
 if (!gpuMessage.empty()) liveMessage += L"\r\n" + gpuMessage;
 if (!fpsMessage.empty()) liveMessage = fpsMessage + L"\r\n" + liveMessage;
 auto ovLetter = fresh ? field(state, L"driverPresetOverride") : L"";
 if (!ovLetter.empty()) liveMessage += L"\r\nNVIDIA App DLSS Override active (" + ovLetter + L"): set to 'Use 3D application setting'.";
 if (!commandMessage.empty()) liveMessage += L"\r\n" + commandMessage;

 dashboardPoll();
 jitterTick(vrchatRunning);
 if (vrSystem) vrOverlay.poll(buildOverlayState(), handleOverlayAction);

 if (recorder.running()) {
  recorder.setHud(hudInfo(bridgeState, fresh));
  auto failure = recorder.failure();
  if (!failure.empty()) {
   recorder.stop(); recordFlag(false); recordMessage = L"Recording failed: " + failure;
   if (recordButton) { SetWindowTextW(recordButton, L"Record video"); InvalidateRect(recordButton, nullptr, TRUE); }
  } else recordMessage = recorder.summary() + L"\r\n" + recorder.path();
  static std::wstring lastRec;
  if (recordLabel && recordMessage != lastRec) { lastRec = recordMessage; SetWindowTextW(recordLabel, recordMessage.c_str()); }
 }

 auto setIf = [](HWND h, const std::wstring& v, std::wstring& c) {
  if (h && v != c) { c = v; SetWindowTextW(h, v.c_str()); InvalidateRect(h, nullptr, TRUE); }
 };
 std::wstring hdr = selectedMode == 2 ? L"Mode: DLSS" : L"Mode: Original";
 if (!fpsMessage.empty()) hdr += L"  |  " + fpsMessage;
 else if (fresh) hdr += L"  |  SteamVR Connected";
 else hdr += L"  |  SteamVR Idle";
 if (vrOverlay.active()) hdr += L"  |  VR Overlay Ready";
 static std::wstring cHdr, cLive, cSetup;
 setIf(headerStatus, hdr, cHdr);
 setIf(statusLabel, liveMessage, cLive);
 setIf(setupLabel, setupMessage, cSetup);
}

// ---- Theme drawing ----
LRESULT handleCtlColor(UINT msg, WPARAM wp, LPARAM lp, bool inHeader) {
 HDC dc = HDC(wp); HWND ctrl = HWND(lp);
 const bool enabled = IsWindowEnabled(ctrl) != 0;
 if (msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLOREDIT) {
  SetTextColor(dc, enabled ? kTextWhite : kTextDisabled);
  SetBkColor(dc, kBgCard);
  return LRESULT(brBgCard);
 }
 COLORREF fg = kTextWhite;
 if (!enabled) fg = kTextDisabled;
 else if (warnStatics.count(ctrl)) fg = kTextWarn;
 else if (blueStatics.count(ctrl)) fg = kTextBlue;
 else if (mutedStatics.count(ctrl)) fg = kTextMuted;
 SetTextColor(dc, fg);
 SetBkColor(dc, inHeader ? kBgHeader : kBgMain);
 return LRESULT(inHeader ? brBgHeader : brBgMain);
}
void drawOwnerButton(const DRAWITEMSTRUCT* dis) {
 HDC dc = dis->hDC; RECT rc = dis->rcItem;
 const UINT id = dis->CtlID;
 const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
 const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
 const bool focused = (dis->itemState & ODS_FOCUS) != 0;
 wchar_t text[256]{}; GetWindowTextW(dis->hwndItem, text, 256);

 if (id >= kCatBaseId && id < kCatBaseId + UINT(sections.size())) {
  const auto& sec = sections[id - kCatBaseId];
  HBRUSH bg = CreateSolidBrush(pressed ? kBgBtnPressed : (sec.open ? kBgCatOpen : kBgCatClosed));
  FillRect(dc, &rc, bg); DeleteObject(bg);
  RECT bar{rc.left, rc.top, rc.left + S(4), rc.bottom};
  HBRUSH ab = CreateSolidBrush(sec.open ? kBlueAccent : kBorderSubtle);
  FillRect(dc, &bar, ab); DeleteObject(ab);
  HPEN pen = CreatePen(PS_SOLID, 1, sec.open ? kBlueAccent : kBorderSubtle);
  HGDIOBJ op = SelectObject(dc, pen);
  MoveToEx(dc, rc.left, rc.bottom - 1, nullptr); LineTo(dc, rc.right, rc.bottom - 1);
  SelectObject(dc, op); DeleteObject(pen);
  SetBkMode(dc, TRANSPARENT);
  HGDIOBJ of = SelectObject(dc, fontBold);
  SetTextColor(dc, kBlueAccent);
  RECT chev{rc.left + S(12), rc.top, rc.left + S(32), rc.bottom};
  DrawTextW(dc, sec.open ? L"\u25BC" : L"\u25B6", -1, &chev, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  SetTextColor(dc, kTextWhite);
  RECT tr{rc.left + S(32), rc.top, rc.right - S(12), rc.bottom};
  DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(dc, of);
  return;
 }

 if (ownerChecks.count(dis->hwndItem)) {
  const bool checked = ownerChecks[dis->hwndItem];
  const bool inHdr = (dis->hwndItem == lowerCheck);
  FillRect(dc, &rc, inHdr ? brBgHeader : brBgMain);
  const int box = S(16);
  const int bx = rc.left + S(1);
  const int by = rc.top + ((rc.bottom - rc.top) - box) / 2;
  HBRUSH boxBg = CreateSolidBrush(disabled ? kBgBtnDis : (checked ? kBlueAccent : kBgCard));
  HPEN boxPen = CreatePen(PS_SOLID, focused ? std::max(1, S(2)) : 1, disabled ? kBorderDis : ((checked || focused) ? kBlueBorder : kBorderSubtle));
  HGDIOBJ ob = SelectObject(dc, boxBg), op = SelectObject(dc, boxPen);
  RoundRect(dc, bx, by, bx + box, by + box, S(4), S(4));
  SelectObject(dc, ob); SelectObject(dc, op);
  DeleteObject(boxBg); DeleteObject(boxPen);
  if (checked) {
   HPEN ck = CreatePen(PS_SOLID, std::max(2, S(2)), disabled ? kTextDisabled : kTextWhite);
   HGDIOBJ ock = SelectObject(dc, ck);
   MoveToEx(dc, bx + S(3), by + box / 2, nullptr);
   LineTo(dc, bx + S(6), by + box - S(4));
   LineTo(dc, bx + box - S(3), by + S(4));
   SelectObject(dc, ock); DeleteObject(ck);
  }
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, disabled ? kTextDisabled : kTextWhite);
  HGDIOBJ of = SelectObject(dc, fontRegular);
  RECT tr{bx + box + S(8), rc.top, rc.right, rc.bottom};
  DrawTextW(dc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  SelectObject(dc, of);
  return;
 }

 const bool isMode = (id == 100 || id == 101);
 const bool isActive = (id == 100 && selectedMode == 0) || (id == 101 && selectedMode == 2);
 COLORREF fillCol = disabled ? kBgBtnDis : (isActive ? kBlueActive : (pressed ? kBgBtnPressed : kBgBtn));
 COLORREF borderCol = disabled ? kBorderDis : ((isActive || focused) ? kBlueBorder : kBorderSubtle);
 COLORREF textCol = disabled ? kTextDisabled : kTextWhite;
 HBRUSH bg = CreateSolidBrush(fillCol);
 HPEN pen = CreatePen(PS_SOLID, (isActive || focused) ? std::max(1, S(2)) : 1, borderCol);
 HGDIOBJ ob = SelectObject(dc, bg), op = SelectObject(dc, pen);
 RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, S(6), S(6));
 SelectObject(dc, ob); SelectObject(dc, op);
 DeleteObject(bg); DeleteObject(pen);
 SetBkMode(dc, TRANSPARENT); SetTextColor(dc, textCol);
 HGDIOBJ of = SelectObject(dc, isMode ? fontBold : fontRegular);
 RECT tr = rc; if (pressed) { tr.left += 1; tr.top += 1; }
 DrawTextW(dc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
 SelectObject(dc, of);
}
LRESULT CALLBACK scrollProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
 switch (message) {
 case WM_ERASEBKGND: { RECT rc; GetClientRect(hwnd, &rc); FillRect(HDC(wp), &rc, brBgMain); return 1; }
 case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX:
  return handleCtlColor(message, wp, lp, false);
 case WM_DRAWITEM: drawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); return TRUE;
 case WM_VSCROLL: {
  SCROLLINFO si{}; si.cbSize = sizeof(si); si.fMask = SIF_ALL; GetScrollInfo(hwnd, SB_VERT, &si);
  int pos = scrollPos;
  switch (LOWORD(wp)) {
  case SB_LINEUP: pos -= S(44); break; case SB_LINEDOWN: pos += S(44); break;
  case SB_PAGEUP: pos -= int(si.nPage); break; case SB_PAGEDOWN: pos += int(si.nPage); break;
  case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
  case SB_TOP: pos = 0; break; case SB_BOTTOM: pos = scrollContentHeight; break;
  }
  scrollTo(pos); return 0;
 }
 case WM_MOUSEWHEEL: scrollWheel(wp); return 0;
 case WM_COMMAND: case WM_HSCROLL: return SendMessageW(window, message, wp, lp);
 }
 return DefWindowProcW(hwnd, message, wp, lp);
}
void enableDarkTitleBar(HWND hwnd) {
 HMODULE dwm = LoadLibraryW(L"dwmapi.dll"); if (!dwm) return;
 using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
 if (auto fn = reinterpret_cast<Fn>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
  BOOL dark = TRUE;
  if (FAILED(fn(hwnd, 20, &dark, sizeof(dark)))) fn(hwnd, 19, &dark, sizeof(dark));
 }
 FreeLibrary(dwm);
}
void applyFontsToAll() {
 for (const auto& hc : headerCtrls) if (hc.h && hc.font && *hc.font) SendMessageW(hc.h, WM_SETFONT, WPARAM(*hc.font), FALSE);
 for (const auto& sec : sections) {
  if (sec.headerBtn && fontBold) SendMessageW(sec.headerBtn, WM_SETFONT, WPARAM(fontBold), FALSE);
  for (const auto& c : sec.children) {
   HFONT f = (c.font && *c.font) ? *c.font : fontRegular;
   if (c.h && f) SendMessageW(c.h, WM_SETFONT, WPARAM(f), FALSE);
  }
 }
}
void layoutHeader() {
 HDWP hdwp = BeginDeferWindowPos(int(headerCtrls.size()));
 for (const auto& hc : headerCtrls)
  if (hdwp && hc.h) hdwp = DeferWindowPos(hdwp, hc.h, nullptr, S(hc.x), S(hc.y), S(hc.w), S(hc.hgt), SWP_NOZORDER | SWP_NOACTIVATE);
 if (hdwp) EndDeferWindowPos(hdwp);
}

LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
 switch (message) {
 case WM_GETMINMAXINFO: {
  auto* m = reinterpret_cast<MINMAXINFO*>(lp);
  const DWORD style = (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX) | WS_CLIPCHILDREN;
  RECT minRc{0, 0, S(kClientWidth), S(480)};
  adjustRectForDpi(&minRc, style, FALSE, 0, g_dpi);
  RECT work{0, 0, 1920, 1080}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const int trackW = std::min(std::max(320, int(work.right - work.left)), int(minRc.right - minRc.left));
  m->ptMinTrackSize.x = m->ptMaxTrackSize.x = trackW;
  m->ptMinTrackSize.y = std::min(std::max(320, int(work.bottom - work.top)), int(minRc.bottom - minRc.top));
  return 0;
 }
 case WM_DPICHANGED: {
  g_dpi = HIWORD(wp); recreateFonts(); applyFontsToAll();
  const RECT* r = reinterpret_cast<const RECT*>(lp);
  SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
  layoutHeader();
  if (scrollPane) { RECT rc; GetClientRect(hwnd, &rc); MoveWindow(scrollPane, 0, S(kHeaderHeight), rc.right, std::max(1, int(rc.bottom) - S(kHeaderHeight)), TRUE); }
  reflowLayout();
  RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
  return 0;
 }
 case WM_SIZE:
  if (scrollPane) { RECT rc; GetClientRect(hwnd, &rc); MoveWindow(scrollPane, 0, S(kHeaderHeight), rc.right, std::max(1, int(rc.bottom) - S(kHeaderHeight)), TRUE); updateScrollBar(); }
  return 0;
 case WM_ERASEBKGND: {
  RECT rc; GetClientRect(hwnd, &rc);
  RECT hdr{0, 0, rc.right, S(kHeaderHeight)}; FillRect(HDC(wp), &hdr, brBgHeader);
  RECT div{0, S(kHeaderHeight) - std::max(1, S(2)), rc.right, S(kHeaderHeight)};
  HBRUSH ab = CreateSolidBrush(kBlueAccent); FillRect(HDC(wp), &div, ab); DeleteObject(ab);
  return 1;
 }
 case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX:
  return handleCtlColor(message, wp, lp, true);
 case WM_DRAWITEM: drawOwnerButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp)); return TRUE;
 case WM_MOUSEWHEEL: scrollWheel(wp); return 0;
 case WM_CLOSE:
  if (setupProcess) { MessageBoxW(hwnd, L"Please wait for the SteamVR install/uninstall operation to finish before closing.", L"DLSSVRCHAT", MB_OK | MB_ICONWARNING); return 0; }
  DestroyWindow(hwnd); return 0;
 case WM_CREATE: {
  window = hwnd; g_dpi = windowDpi(hwnd); enableDarkTitleBar(hwnd);
  brBgMain = CreateSolidBrush(kBgMain); brBgHeader = CreateSolidBrush(kBgHeader); brBgCard = CreateSolidBrush(kBgCard);
  recreateFonts();
  headerCtrls.clear(); mutedStatics.clear(); blueStatics.clear(); warnStatics.clear(); ownerChecks.clear();
  gpuInfo = preflight::detectGpu();

  HWND tipWindow = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd, nullptr, nullptr, nullptr);
  SendMessageW(tipWindow, TTM_SETMAXTIPWIDTH, 0, S(460));
  SendMessageW(tipWindow, TTM_SETDELAYTIME, TTDT_AUTOPOP, 24000);
  auto tip = [&](HWND c, const wchar_t* text) {
   if (!c || !text || !tipWindow) return c;
   TOOLINFOW ti{}; ti.cbSize = TTTOOLINFOW_V1_SIZE; ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
   ti.hwnd = GetParent(c); ti.uId = UINT_PTR(c); ti.lpszText = const_cast<wchar_t*>(text);
   SendMessageW(tipWindow, TTM_ADDTOOLW, 0, LPARAM(&ti)); return c;
  };
  const auto ini = stateFolder + L"\\control.ini";

  // ---- FIXED TOP HEADER ----
  auto addHdr = [&](HWND c, int x, int y, int w, int h, HFONT* fp) {
   headerCtrls.push_back({c, x, y, w, h, fp});
   if (c && fp && *fp) SendMessageW(c, WM_SETFONT, WPARAM(*fp), TRUE);
   return c;
  };
  auto hLabel = [&](const wchar_t* text, int x, int y, int w, int h, HFONT* fp = nullptr, bool muted = false, bool blue = false) {
   auto c = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_NOTIFY, S(x), S(y), S(w), S(h), hwnd, nullptr, nullptr, nullptr);
   if (!fp) fp = &fontRegular;
   if (muted) mutedStatics.insert(c); if (blue) blueStatics.insert(c);
   return addHdr(c, x, y, w, h, fp);
  };
  hLabel(L"DLSSVRCHAT v1.0", 16, 10, 190, 28, &fontTitle, false, true);
  headerStatus = hLabel(L"Mode: Original  |  SteamVR Idle", 210, 15, 494, 22, &fontSmall, false, false);
  const wchar_t* modeNames[2] = {L"Original  (Native VRChat)", L"DLSS  (Active)"};
  for (int i = 0; i < 2; ++i) {
   const int x = 16 + i * 340;
   radios[i] = CreateWindowW(L"BUTTON", modeNames[i], WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
    S(x), S(46), S(328), S(42), hwnd, HMENU(INT_PTR(100 + i)), nullptr, nullptr);
   addHdr(radios[i], x, 46, 328, 42, &fontBold);
   tip(radios[i], i ? tips::kDlss : tips::kOriginal);
  }
  scaleLabel = hLabel(L"", 16, 98, 668, 20, &fontSmall, false, false);
  scaleSlider = CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_AUTOTICKS,
   S(12), S(118), S(676), S(30), hwnd, HMENU(INT_PTR(210)), nullptr, nullptr);
  addHdr(scaleSlider, 12, 118, 676, 30, nullptr);
  tip(scaleSlider, tips::kScale); tip(scaleLabel, tips::kScale);
  SendMessageW(scaleSlider, TBM_SETRANGE, TRUE, MAKELPARAM(0, 7)); SendMessageW(scaleSlider, TBM_SETTICFREQ, 1, 0);
  setScale(int(GetPrivateProfileIntW(L"DLSSFLOW3", L"scale", 4, ini.c_str())), false);

  lowerCheck = CreateWindowW(L"BUTTON", L"Auto-lower VRChat resolution while DLSS runs (restores SteamVR setting on exit)",
   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, S(16), S(156), S(668), S(24), hwnd, HMENU(INT_PTR(211)), nullptr, nullptr);
  ownerChecks[lowerCheck] = true;
  addHdr(lowerCheck, 16, 156, 668, 24, &fontRegular); tip(lowerCheck, tips::kLower);

  // ---- SCROLL PANE ----
  RECT rc; GetClientRect(hwnd, &rc);
  scrollPane = CreateWindowExW(WS_EX_CONTROLPARENT, L"DLSSVRCHATScroll", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
   0, S(kHeaderHeight), rc.right, std::max(1, int(rc.bottom) - S(kHeaderHeight)), hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);

  sections.clear();
  auto beginSec = [&](const wchar_t* title, bool open) -> Section& {
   const int idx = int(sections.size());
   Section s; s.title = title; s.open = open;
   s.headerBtn = CreateWindowW(L"BUTTON", title, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
    S(16), 0, S(kClientWidth - 52), S(34), scrollPane, HMENU(INT_PTR(kCatBaseId + idx)), nullptr, nullptr);
   SendMessageW(s.headerBtn, WM_SETFONT, WPARAM(fontBold), TRUE);
   sections.push_back(std::move(s)); return sections.back();
  };
  auto addC = [&](Section& sec, HWND c, int x, int y, int w, int h, HFONT* fp = nullptr, bool isCombo = false) {
   sec.children.push_back({c, x, y, w, h, fp, isCombo});
   sec.contentHeight = std::max(sec.contentHeight, y + h + 4);
   return c;
  };
  auto sLabel = [&](Section& sec, const wchar_t* text, int x, int y, int w, int h, bool muted = false, bool blue = false, bool warn = false, HFONT* fp = nullptr) {
   if (!fp) fp = &fontRegular;
   auto c = CreateWindowW(L"STATIC", text, WS_CHILD | SS_NOTIFY, S(x), S(y), S(w), S(h), scrollPane, nullptr, nullptr, nullptr);
   SendMessageW(c, WM_SETFONT, WPARAM(*fp), TRUE);
   if (muted) mutedStatics.insert(c); if (blue) blueStatics.insert(c); if (warn) warnStatics.insert(c);
   return addC(sec, c, x, y, w, h, fp, false);
  };
  auto sBtn = [&](Section& sec, const wchar_t* text, int id, int x, int y, int w, int h = 34) {
   auto c = CreateWindowW(L"BUTTON", text, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, S(x), S(y), S(w), S(h), scrollPane, HMENU(INT_PTR(id)), nullptr, nullptr);
   SendMessageW(c, WM_SETFONT, WPARAM(fontRegular), TRUE);
   return addC(sec, c, x, y, w, h, &fontRegular, false);
  };
  auto sCheck = [&](Section& sec, const wchar_t* text, int id, int x, int y, int w, int h = 24) {
   auto c = CreateWindowW(L"BUTTON", text, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW, S(x), S(y), S(w), S(h), scrollPane, HMENU(INT_PTR(id)), nullptr, nullptr);
   SendMessageW(c, WM_SETFONT, WPARAM(fontRegular), TRUE);
   ownerChecks[c] = false;
   return addC(sec, c, x, y, w, h, &fontRegular, false);
  };
  auto sCombo = [&](Section& sec, int id, int x, int y, int w) {
   auto c = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, S(x), S(y), S(w), S(220), scrollPane, HMENU(INT_PTR(id)), nullptr, nullptr);
   SendMessageW(c, WM_SETFONT, WPARAM(fontRegular), TRUE); installWheelHook(c);
   return addC(sec, c, x, y, w, 26, &fontRegular, true);
  };
  auto sTrack = [&](Section& sec, int id, int x, int y, int w, int h = 30) {
   auto c = CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_TABSTOP | TBS_AUTOTICKS, S(x), S(y), S(w), S(h), scrollPane, HMENU(INT_PTR(id)), nullptr, nullptr);
   installWheelHook(c);
   return addC(sec, c, x, y, w, h, nullptr, false);
  };

  // ---- SECTION 0: Setup & Compatibility ----
  {Section& sec = beginSec(L"Setup & Compatibility", true);
   sLabel(sec,
    L"Compatibility: Tested ONLY on Valve Index (80 Hz). Built for native SteamVR PCVR headsets (Index / Vive / Bigscreen Beyond) + NVIDIA RTX GPU. "
    L"Not tested on Quest/Pico streaming; does not work on Oculus Runtime, VDXR, or AMD/Intel GPUs. Zero VRChat files modified (OSC + D4N1 avatar only).",
    16, 4, 656, 52, false, false, true, &fontSmall);
   tip(sBtn(sec, L"Install into SteamVR", 200, 16, 62, 160, 34), tips::kInstall);
   tip(sBtn(sec, L"Uninstall / Revert", 201, 184, 62, 160, 34), tips::kRevert);
   tip(sBtn(sec, L"Start SteamVR", 203, 352, 62, 152, 34), tips::kStartVr);
   tip(sBtn(sec, L"Avatar Setup Guide", 204, 512, 62, 160, 34), tips::kAvatarHelp);
   index80Check = tip(sCheck(sec, L"Set Valve Index refresh rate to 80 Hz on Install (Index only; leave off for other headsets)", 215, 16, 104, 656, 24), tips::kIndex80Hz);
   setupLabel = sLabel(sec, L"", 16, 134, 656, 38, false, true, false, &fontSmall);
   safeModeLabel = sLabel(sec, L"", 16, 176, 500, 32, false, false, true, &fontSmall);
   clearSafeBtn = sBtn(sec, L"Clear Safe Mode", 216, 524, 176, 148, 28);
   EnableWindow(clearSafeBtn, FALSE);
   std::wstring gpuLine = L"GPU: " + (gpuInfo.found ? gpuInfo.name : L"Not detected") + (gpuInfo.isRtx ? L" (RTX supported)" : L" (NVIDIA RTX required)");
   sLabel(sec, gpuLine.c_str(), 16, 214, 656, 22, true, false, !gpuInfo.isRtx, &fontSmall);
   statusLabel = sLabel(sec, L"Waiting for SteamVR compositor status...", 16, 240, 656, 112, false, false, false, &fontSmall);
  }

  // ---- SECTION 1: Image Quality & SteamVR Overlay ----
  {Section& sec = beginSec(L"Image Quality, Foveation & In-VR Overlay", true);
   sLabel(sec, L"DLSS model:", 16, 8, 120, 22);
   presetCombo = tip(sCombo(sec, 213, 140, 4, 210), tips::kDlssPreset);
   for (auto n : kPresetNames) SendMessageW(presetCombo, CB_ADDSTRING, 0, LPARAM(n));
   sharpenLabel = sLabel(sec, L"", 366, 4, 306, 20, false, false, false, &fontSmall);
   sharpenSlider = sTrack(sec, 229, 362, 24, 310, 30);
   tip(sharpenSlider, tips::kSharpen); tip(sharpenLabel, tips::kSharpen);
   SendMessageW(sharpenSlider, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100)); SendMessageW(sharpenSlider, TBM_SETTICFREQ, 25, 0);

   sLabel(sec, L"Fixed foveation:", 16, 64, 120, 22);
   foveateCombo = tip(sCombo(sec, 220, 140, 60, 210), tips::kFoveate);
   for (auto n : kFoveateNames) SendMessageW(foveateCombo, CB_ADDSTRING, 0, LPARAM(n));

   sLabel(sec, L"Supersample:", 366, 64, 96, 22);
   superCombo = tip(sCombo(sec, 228, 464, 60, 208), tips::kSuper);
   for (auto n : kSuperNames) SendMessageW(superCombo, CB_ADDSTRING, 0, LPARAM(n));

   adaptFovCheck = tip(sCheck(sec, L"Adaptive foveation (50%–80%)", 221, 16, 102, 236, 24), tips::kAdaptiveFov);
   adaptDenCheck = tip(sCheck(sec, L"Adaptive DLSS density (40%–115%)", 222, 260, 102, 260, 24), tips::kAdaptiveDen);
   adaptFpsLabel = sLabel(sec, L"", 16, 132, 260, 20, false, false, false, &fontSmall);
   adaptFpsSlider = sTrack(sec, 223, 12, 152, 340, 30);
   SendMessageW(adaptFpsSlider, TBM_SETRANGE, TRUE, MAKELPARAM(45, 144)); SendMessageW(adaptFpsSlider, TBM_SETTICFREQ, 15, 0);
   tip(adaptFpsLabel, tips::kAdaptiveFps); tip(adaptFpsSlider, tips::kAdaptiveFps);

   vrOverlayCheck = tip(sCheck(sec, L"Show DLSSVRCHAT tab in SteamVR Dashboard (in-VR toggle & settings)", 224, 16, 190, 656, 24), tips::kVrOverlay);
  }

  // ---- SECTION 2: Developer & Debug Tools (collapsed by default) ----
  {Section& sec = beginSec(L"Developer & Debug Tools", false);
   sLabel(sec, L"Debug view:", 16, 10, 100, 22);
   dbgView = tip(sCombo(sec, 500, 120, 6, 230), tips::kDebugView);
   const wchar_t* dbgNames[5] = {L"Off", L"Carrier masks (D4N1)", L"Depth", L"Motion (displacement)", L"UI / Personal Mirror mask"};
   for (auto n : dbgNames) SendMessageW(dbgView, CB_ADDSTRING, 0, LPARAM(n));
   const int curDbg = int(GetPrivateProfileIntW(L"DLSSFLOW3", L"debugOverlay", 0, ini.c_str()));
   const int dbgVals[5] = {0, 1, 2, 4, 5};
   int selDbg = 0; for (int k = 0; k < 5; ++k) if (dbgVals[k] == curDbg) selDbg = k;
   SendMessageW(dbgView, CB_SETCURSEL, selDbg, 0);

   dbgTiming = tip(sCheck(sec, L"Frame-timing strip", 502, 366, 8, 180, 24), tips::kDebugTiming);
   setCheckState(dbgTiming, GetPrivateProfileIntW(L"DLSSFLOW3", L"debugTiming", 0, ini.c_str()) != 0);

   loggingCheck = tip(sCheck(sec, L"Enable diagnostic logging (diag-log, lever-log, jitter-driver.log)", 206, 16, 44, 420, 24), tips::kLogging);
   ageButton = tip(sBtn(sec, L"", 209, 446, 40, 226, 30), tips::kAge);

   recordButton = tip(sBtn(sec, L"Record video", 260, 16, 82, 140, 32), tips::kRecord);
   recordBitrate = tip(sCombo(sec, 263, 164, 85, 100), tips::kRecordBitrate);
   for (int b : rec::kBitrates) SendMessageW(recordBitrate, CB_ADDSTRING, 0, LPARAM((std::to_wstring(b) + L" Mbps").c_str()));
   { int curB = recordMbps(), p = 0; for (int k = 0; k < 4; ++k) if (rec::kBitrates[k] == curB) p = k; SendMessageW(recordBitrate, CB_SETCURSEL, p, 0); }
   tip(sBtn(sec, L"Open recordings", 261, 272, 82, 140, 32), tips::kOpenRecordings);
   recordLabel = sLabel(sec, recordMessage.c_str(), 420, 80, 252, 44, true, false, false, &fontSmall);
   recordFlag(false);

   tip(sBtn(sec, L"Check Status", 202, 16, 132, 146, 32), tips::kCheck);
   tip(sBtn(sec, L"Copy Diagnostics", 207, 170, 132, 160, 32), tips::kCopyDiag);
   tip(sBtn(sec, L"Open Logs Folder", 205, 338, 132, 160, 32), tips::kDiagnostics);
   tip(sBtn(sec, L"Licenses & Notices", 208, 506, 132, 166, 32), tips::kNotices);
  }

  // Load persisted settings with v1 defaults
  setLowerRes(GetPrivateProfileIntW(L"DLSSFLOW3", L"lowerResolution", 1, ini.c_str()) != 0, false);
  {
   const int storedSh = int(GetPrivateProfileIntW(L"DLSSFLOW3", L"sharpen", -1, ini.c_str()));
   setSharpen(storedSh < 0 ? 65 : storedSh, false);
  }
  setFoveateVal(int(GetPrivateProfileIntW(L"DLSSFLOW3", L"foveate", 65, ini.c_str())), false);
  setAdaptiveFov(GetPrivateProfileIntW(L"DLSSFLOW3", L"adaptiveFoveate", 0, ini.c_str()) != 0, false);
  setAdaptiveDen(GetPrivateProfileIntW(L"DLSSFLOW3", L"adaptiveDensity", 0, ini.c_str()) != 0, false);
  setAdaptiveFps(int(GetPrivateProfileIntW(L"DLSSFLOW3", L"adaptiveTargetFps", 80, ini.c_str())), false);
  {
   const int storedPr = int(GetPrivateProfileIntW(L"DLSSFLOW3", L"presetChoice", -1, ini.c_str()));
   if (storedPr >= 0 && storedPr < 6) setPreset(storedPr, false);
   else {
    const int pv = int(GetPrivateProfileIntW(L"DLSSFLOW3", L"dlssPreset", 0, ini.c_str()));
    int idx = 0; for (int i = 0; i < 6; ++i) if (kPresetValues[i] == pv) idx = i;
    setPreset(idx, false);
   }
  }
  setSuper(int(GetPrivateProfileIntW(L"DLSSFLOW3", L"supersample", 0, ini.c_str())), false);
  setVrOverlay(GetPrivateProfileIntW(L"DLSSFLOW3", L"vrOverlay", 1, ini.c_str()) != 0, false);
  setLogging(GetPrivateProfileIntW(L"DLSSFLOW3", L"logging", 0, ini.c_str()) != 0, false);
  setAgeLimit(int(GetPrivateProfileIntW(L"DLSSFLOW3", L"presentAgeMs", 40, ini.c_str())), false);

  reflowLayout();
  resolution.load(ini);
  if (resolution.lowered && !runningProcesses().vrserver) runSetup(L"RestoreResolution");
  selectedMode = -1; setMode(0); leverUnlatch = false;
  SetTimer(hwnd, 1, 500, nullptr);
  SetTimer(hwnd, 2, 33, nullptr);
  if (!setupProcess) runSetup(L"Status");
  return 0;
 }
 case WM_COMMAND: {
  const WORD id = LOWORD(wp), code = HIWORD(wp);
  if (id >= kCatBaseId && id < kCatBaseId + WORD(sections.size())) {
   sections[id - kCatBaseId].open = !sections[id - kCatBaseId].open;
   reflowLayout(); return 0;
  }
  if (id == 213 && code == CBN_SELCHANGE) { setPreset(int(SendMessageW(presetCombo, CB_GETCURSEL, 0, 0))); return 0; }
  if (id == 220 && code == CBN_SELCHANGE) {
   const int idx = std::clamp(int(SendMessageW(foveateCombo, CB_GETCURSEL, 0, 0)), 0, 3);
   setFoveateVal(kFoveateVals[idx]); return 0;
  }
  if (id == 228 && code == CBN_SELCHANGE) { setSuper(int(SendMessageW(superCombo, CB_GETCURSEL, 0, 0))); return 0; }
  if (id == 500 && code == CBN_SELCHANGE) {
   const int dbgVals[5] = {0, 1, 2, 4, 5};
   const int idx = std::clamp(int(SendMessageW(dbgView, CB_GETCURSEL, 0, 0)), 0, 4);
   writeIni(L"debugOverlay", dbgVals[idx] ? std::to_wstring(dbgVals[idx]).c_str() : nullptr);
   return 0;
  }
  if (id == 263 && code == CBN_SELCHANGE) {
   const int k = std::clamp(int(SendMessageW(recordBitrate, CB_GETCURSEL, 0, 0)), 0, 3);
   writeIni(L"recordBitrate", std::to_wstring(rec::kBitrates[k]).c_str()); return 0;
  }
  switch (id) {
  case 100: setMode(0); break;
  case 101: setMode(2); break;
  case 211: setLowerRes(toggleCheckState(lowerCheck)); break;
  case 215: index80HzOnInstall = toggleCheckState(index80Check); break;
  case 216: preflight::clearSafeMode(stateFolder); commandMessage = L"Safe mode cleared. Restart SteamVR to resume DLSS."; break;
  case 221: setAdaptiveFov(toggleCheckState(adaptFovCheck)); break;
  case 222: setAdaptiveDen(toggleCheckState(adaptDenCheck)); break;
  case 224: setVrOverlay(toggleCheckState(vrOverlayCheck)); break;
  case 502: writeIni(L"debugTiming", toggleCheckState(dbgTiming) ? L"1" : nullptr); break;
  case 206: setLogging(toggleCheckState(loggingCheck)); break;
  case 209: setAgeLimit(ageLimitMs == 40 ? 55 : 40); break;
  case 260: recordToggle(); break;
  case 261: ShellExecuteW(hwnd, L"open", rec::folder().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
  case 200: runSetup(L"Install"); break;
  case 201: runSetup(L"Revert"); break;
  case 202: runSetup(L"Status"); break;
  case 203: ShellExecuteW(hwnd, L"open", L"steam://rungameid/250820", nullptr, nullptr, SW_SHOWNORMAL); break;
  case 204: {
   auto p = fs::path(root) / L"avatar" / L"README.txt";
   if (!fs::exists(p)) p = fs::path(root) / L"README.txt";
   ShellExecuteW(hwnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
  }
  case 205: ShellExecuteW(hwnd, L"open", stateFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
  case 207: copyDiagnosticsToClipboard(); break;
  case 208: {
   auto p = fs::path(root) / L"THIRD_PARTY_NOTICES.md";
   if (!fs::exists(p)) p = fs::path(root) / L"licenses";
   ShellExecuteW(hwnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
  }
  }
  return 0;
 }
 case WM_HSCROLL:
  if (HWND(lp) == scaleSlider) { int p = int(SendMessageW(scaleSlider, TBM_GETPOS, 0, 0)); if (p != scaleIndex) setScale(p); }
  else if (HWND(lp) == sharpenSlider) { int p = int(SendMessageW(sharpenSlider, TBM_GETPOS, 0, 0)); if (p != sharpenStrength) setSharpen(p); }
  else if (HWND(lp) == adaptFpsSlider) { int p = int(SendMessageW(adaptFpsSlider, TBM_GETPOS, 0, 0)); if (p != adaptiveTargetFps) setAdaptiveFps(p); }
  return 0;
 case WM_TIMER:
  if (wp == 1) { connectVr(); updateTick(); }
  else if (wp == 2 && vrSystem && vrOverlay.visible()) {
   vrOverlay.poll(buildOverlayState(), handleOverlayAction);
  }
  return 0;
 case WM_DESTROY:
  if (recorder.running()) { recorder.stop(); recordFlag(false); }
  writeIni(L"mode", L"0");
  pose::writeJitter(stateFolder, false, true, fallbackMilliDeg());
  if (vrchatRunning) sendEnabled(false);
  vrOverlay.releaseGpu();
  if (vrSystem) { resolution.restore(fork); vr::VR_Shutdown(); vrSystem = nullptr; }
  if (setupProcess) CloseHandle(setupProcess);
  if (brBgMain) DeleteObject(brBgMain); if (brBgHeader) DeleteObject(brBgHeader); if (brBgCard) DeleteObject(brBgCard);
  if (fontTitle) DeleteObject(fontTitle); if (fontBold) DeleteObject(fontBold); if (fontRegular) DeleteObject(fontRegular); if (fontSmall) DeleteObject(fontSmall);
  PostQuitMessage(0); return 0;
 }
 return DefWindowProcW(hwnd, message, wp, lp);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
 wchar_t file[MAX_PATH]{}, local[MAX_PATH]{};
 GetModuleFileNameW(nullptr, file, MAX_PATH);
 root = fs::path(file).parent_path().wstring();
 SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local);
 stateFolder = std::wstring(local) + L"\\DLSSVRCHAT";
 CreateDirectoryW(stateFolder.c_str(), nullptr);
 HANDLE singleton = CreateMutexW(nullptr, FALSE, L"Local\\DLSSVRCHAT.launcher.v1");
 if (GetLastError() == ERROR_ALREADY_EXISTS) {
  MessageBoxW(nullptr, L"DLSSVRCHAT is already running.", L"DLSSVRCHAT", MB_OK | MB_ICONINFORMATION);
  return 0;
 }
 INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES}; InitCommonControlsEx(&controls);
 WNDCLASSW wc{}; wc.lpfnWndProc = proc; wc.hInstance = instance; wc.lpszClassName = L"DLSSVRCHATWindow"; wc.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&wc);
 WNDCLASSW sc{}; sc.lpfnWndProc = scrollProc; sc.hInstance = instance; sc.lpszClassName = L"DLSSVRCHATScroll"; sc.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&sc);
 g_dpi = windowDpi(nullptr);
 const DWORD style = (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX) | WS_CLIPCHILDREN;
 RECT work{0, 0, 1920, 1080}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
 RECT adj{0, 0, S(kClientWidth), S(kClientHeight)}; adjustRectForDpi(&adj, style, FALSE, 0, g_dpi);
 const int winW = std::min(std::max(320, int(work.right - work.left)), int(adj.right - adj.left));
 const int winH = std::min(std::max(320, int(work.bottom - work.top)), int(adj.bottom - adj.top));
 auto hwnd = CreateWindowW(wc.lpszClassName, L"DLSSVRCHAT v1.0", style, CW_USEDEFAULT, CW_USEDEFAULT, winW, winH, nullptr, nullptr, instance, nullptr);
 ShowWindow(hwnd, show);
 MSG msg{};
 while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
  TranslateMessage(&msg); DispatchMessageW(&msg);
 }
 CloseHandle(singleton);
 return 0;
}
