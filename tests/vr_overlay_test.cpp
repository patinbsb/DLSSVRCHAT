// Offline unit tests for DLSSVRCHAT v1 SteamVR Dashboard Overlay layout/hit-testing and pre-flight helpers.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include "vr_overlay.h"
#include "gpu_preflight.h"

namespace fs = std::filesystem;
static int g_failures = 0;

static void expect(bool ok, const char* what) {
 if (ok) printf("  ok   %s\n", what);
 else { printf("  FAIL %s\n", what); ++g_failures; }
}

int main() {
 vrov::State s{};
 s.mode = 2; s.scaleIndex = 4; s.sharpen = 65; s.foveate = 65; s.presetChoice = 0;
 auto btns = vrov::buildLayout(s);
 expect(btns.size() >= 20, "overlay builds all control buttons");

 // Every button must lie cleanly inside 800x620 and not overlap any other button.
 bool allInBounds = true, noOverlap = true;
 for (size_t i = 0; i < btns.size(); ++i) {
  const RECT& a = btns[i].rc;
  if (a.left < 0 || a.top < 0 || a.right > vrov::kW || a.bottom > vrov::kH || a.right <= a.left || a.bottom <= a.top)
   allInBounds = false;
  for (size_t j = i + 1; j < btns.size(); ++j) {
   const RECT& b = btns[j].rc;
   if (a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top) noOverlap = false;
  }
 }
 expect(allInBounds, "all overlay buttons fit inside 800x620");
 expect(noOverlap, "no overlay buttons overlap");

 // Verify hitTest returns the exact button at the center of every button.
 bool hitsOk = true;
 for (size_t i = 0; i < btns.size(); ++i) {
  const int cx = (btns[i].rc.left + btns[i].rc.right) / 2;
  const int cy = (btns[i].rc.top + btns[i].rc.bottom) / 2;
  if (vrov::hitTest(btns, cx, cy) != int(i)) hitsOk = false;
 }
 expect(hitsOk, "hitTest finds every button at its center");
 expect(vrov::hitTest(btns, 0, 0) == -1, "hitTest misses empty top-left margin");
 expect(vrov::hitTest(btns, 400, 30) == -1, "hitTest misses header banner");

 // Verify active-state flags match State.
 bool dlssActive = false, origActive = false, fov65Active = false, sh65Active = false;
 for (const auto& b : btns) {
  if (b.action == vrov::Action::ModeDlss) dlssActive = b.active;
  if (b.action == vrov::Action::ModeOriginal) origActive = b.active;
  if (b.action == vrov::Action::Foveate65) fov65Active = b.active;
  if (b.action == vrov::Action::SharpenPreset65) sh65Active = b.active;
 }
 expect(dlssActive && !origActive, "DLSS mode button active, Original inactive");
 expect(fov65Active && sh65Active, "65% foveation and 65% sharpen presets active");

 // Safe-mode boot-guard file detection and clear.
 const fs::path tmpDir = fs::temp_directory_path() / L"dlssvrchat_preflight_test";
 std::error_code ec; fs::remove_all(tmpDir, ec); fs::create_directories(tmpDir, ec);
 expect(!preflight::isSafeModeActive(tmpDir.wstring()), "safe mode inactive when boot-guard.txt absent");
 WritePrivateProfileStringW(L"guard", L"safeMode", L"1", (tmpDir / L"boot-guard.txt").c_str());
 expect(preflight::isSafeModeActive(tmpDir.wstring()), "safe mode detected when safeMode=1");
 preflight::clearSafeMode(tmpDir.wstring());
 expect(!preflight::isSafeModeActive(tmpDir.wstring()), "clearSafeMode removes boot-guard.txt");
 expect(preflight::isTempPath(tmpDir.wstring()), "isTempPath detects temp directory");
 expect(!preflight::isTempPath(L"C:\\Tools\\DLSSVRCHAT"), "isTempPath allows normal install directory");
 fs::remove_all(tmpDir, ec);

 if (g_failures) { printf("FAIL (%d)\n", g_failures); return 1; }
 printf("PASS vr overlay & preflight\n");
 return 0;
}
