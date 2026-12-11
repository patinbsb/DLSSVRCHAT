// Native SteamVR Dashboard Overlay for DLSSVRCHAT v1.
// Renders a crisp dark/blue control panel (800x620) onto a D3D11 B8G8R8A8_UNORM texture via an
// offscreen top-down GDI DIB and submits it to vr::VROverlay() only when state or hover changes
// (0% GPU/CPU cost when dashboard is closed).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "openvr.h"
#include "resolution.h"

namespace vrov {

constexpr int kW = 800;
constexpr int kH = 620;
constexpr int kThumb = 128;

enum class Action {
 None = 0,
 ModeOriginal,
 ModeDlss,
 ScaleDown,
 ScaleUp,
 ToggleLowerRes,
 SharpenDown,
 SharpenUp,
 SharpenPreset0,
 SharpenPreset65,
 SharpenPreset100,
 FoveateOff,
 Foveate60,
 Foveate65,
 Foveate70,
 ToggleAdaptiveFov,
 ToggleAdaptiveDen,
 AdaptiveFpsDown,
 AdaptiveFpsUp,
 PresetAuto,
 PresetM,
 PresetL,
 PresetK,
 PresetE,
 RestoreResolution
};

struct State {
 int mode = 0;               // 0 Original, 2 DLSS
 int scaleIndex = 4;         // 0..7
 int panelW = d2res::kNativeW, panelH = d2res::kNativeH;
 bool lowerRes = true;
 int sharpen = 65;           // 0..100
 int foveate = 65;           // 0, 60, 65, 70
 bool adaptiveFoveate = false;
 bool adaptiveDensity = false;
 int adaptiveTargetFps = 80; // 45..144
 int presetChoice = 0;       // 0 Auto, 1 K, 2 M, 3 L, 4 J, 5 E
 bool avatarVerified = false;
 bool vrchatRunning = false;
 double fps = 0.0;
 double hz = 0.0;
 std::wstring statusLine;

 bool operator==(const State& o) const {
  return mode == o.mode && scaleIndex == o.scaleIndex && panelW == o.panelW && panelH == o.panelH &&
   lowerRes == o.lowerRes && sharpen == o.sharpen && foveate == o.foveate &&
   adaptiveFoveate == o.adaptiveFoveate && adaptiveDensity == o.adaptiveDensity &&
   adaptiveTargetFps == o.adaptiveTargetFps && presetChoice == o.presetChoice &&
   avatarVerified == o.avatarVerified && vrchatRunning == o.vrchatRunning &&
   int(std::lround(fps)) == int(std::lround(o.fps)) && int(std::lround(hz)) == int(std::lround(o.hz)) &&
   statusLine == o.statusLine;
 }
 bool operator!=(const State& o) const { return !(*this == o); }
};

struct Button {
 RECT rc{};
 Action action = Action::None;
 std::wstring label;
 bool active = false;
 bool primary = false;
 bool danger = false;
};

inline std::vector<Button> buildLayout(const State& s) {
 std::vector<Button> b;
 b.reserve(24);
 auto add = [&](int x, int y, int w, int h, Action a, const wchar_t* lbl, bool act = false, bool pri = false, bool dng = false) {
  b.push_back({RECT{x, y, x + w, y + h}, a, lbl, act, pri, dng});
 };
 // Mode buttons (y=96..158)
 add(24, 96, 368, 62, Action::ModeOriginal, L"Original  (Native VRChat)", s.mode == 0, true, false);
 add(408, 96, 368, 62, Action::ModeDlss, L"DLSS  (Active)", s.mode == 2, true, false);

 // Resolution / Upscale row (y=200..248)
 add(24, 200, 68, 48, Action::ScaleDown, L"-");
 add(368, 200, 68, 48, Action::ScaleUp, L"+");
 add(452, 200, 324, 48, Action::ToggleLowerRes, s.lowerRes ? L"[ON]  Auto-Lower VRChat Res" : L"[OFF] Auto-Lower VRChat Res", s.lowerRes);

 // Sharpening row (y=292..338)
 add(24, 292, 74, 46, Action::SharpenDown, L"-5%");
 add(232, 292, 74, 46, Action::SharpenUp, L"+5%");
 add(330, 292, 118, 46, Action::SharpenPreset0, L"0% (Off)", s.sharpen == 0);
 add(460, 292, 152, 46, Action::SharpenPreset65, L"65% (Default)", s.sharpen == 65);
 add(624, 292, 152, 46, Action::SharpenPreset100, L"100% (Max)", s.sharpen == 100);

 // Fixed Foveation row (y=380..424)
 add(220, 380, 128, 44, Action::FoveateOff, L"Off", s.foveate == 0);
 add(360, 380, 128, 44, Action::Foveate60, L"60%", s.foveate == 60);
 add(500, 380, 136, 44, Action::Foveate65, L"65% (Rec)", s.foveate == 65);
 add(648, 380, 128, 44, Action::Foveate70, L"70%", s.foveate == 70);

 // Adaptive Foveation / Density row (y=436..478)
 add(24, 436, 224, 42, Action::ToggleAdaptiveFov, s.adaptiveFoveate ? L"[ON]  Adaptive Fovea" : L"[OFF] Adaptive Fovea", s.adaptiveFoveate);
 add(260, 436, 232, 42, Action::ToggleAdaptiveDen, s.adaptiveDensity ? L"[ON]  Adaptive Density" : L"[OFF] Adaptive Density", s.adaptiveDensity);
 add(506, 436, 56, 42, Action::AdaptiveFpsDown, L"-5");
 add(720, 436, 56, 42, Action::AdaptiveFpsUp, L"+5");

 // DLSS Model Preset row (y=502..546)
 add(164, 502, 170, 44, Action::PresetAuto, L"Auto (M / L)", s.presetChoice == 0);
 add(344, 502, 100, 44, Action::PresetM, L"M (T2)", s.presetChoice == 2);
 add(454, 502, 100, 44, Action::PresetL, L"L (T2)", s.presetChoice == 3);
 add(564, 502, 100, 44, Action::PresetK, L"K (T1)", s.presetChoice == 1);
 add(674, 502, 102, 44, Action::PresetE, L"E (Fast)", s.presetChoice == 5);

 // Footer safety button (y=562..602)
 add(24, 562, 290, 40, Action::RestoreResolution, L"Restore SteamVR Resolution", false, false, true);
 return b;
}

inline int hitTest(const std::vector<Button>& buttons, int px, int py) {
 for (size_t i = 0; i < buttons.size(); ++i) {
  const RECT& r = buttons[i].rc;
  if (px >= r.left && px < r.right && py >= r.top && py < r.bottom) return int(i);
 }
 return -1;
}

class DashboardOverlay {
public:
 bool enabled = true;

 ~DashboardOverlay() { shutdown(); }

 bool active() const { return m_main != vr::k_ulOverlayHandleInvalid; }
 bool visible() const {
  if (!active() || !vr::VROverlay()) return false;
  return vr::VROverlay()->IsOverlayVisible(m_main);
 }

 bool init() {
  if (active() || !enabled) return active();
  auto* ov = vr::VROverlay();
  if (!ov) return false;
  if (!ensureD3D()) return false;

  vr::EVROverlayError err = ov->CreateDashboardOverlay("dlssvrchat.v1.dashboard", "DLSSVRCHAT", &m_main, &m_thumb);
  if (err != vr::VROverlayError_None) {
   m_main = vr::k_ulOverlayHandleInvalid;
   m_thumb = vr::k_ulOverlayHandleInvalid;
   return false;
  }
  ov->SetOverlayWidthInMeters(m_main, 2.2f);
  ov->SetOverlayInputMethod(m_main, vr::VROverlayInputMethod_Mouse);
  ov->SetOverlayFlag(m_main, vr::VROverlayFlags_SendVRDiscreteScrollEvents, true);
  vr::HmdVector2_t mouseScale{float(kW), float(kH)};
  ov->SetOverlayMouseScale(m_main, &mouseScale);

  renderThumbnail();
  m_dirty = true;
  return true;
 }

 void shutdown() {
  if (vr::VROverlay()) {
   if (m_main != vr::k_ulOverlayHandleInvalid) vr::VROverlay()->DestroyOverlay(m_main);
   if (m_thumb != vr::k_ulOverlayHandleInvalid) vr::VROverlay()->DestroyOverlay(m_thumb);
  }
  m_main = vr::k_ulOverlayHandleInvalid;
  m_thumb = vr::k_ulOverlayHandleInvalid;
  m_hoverIdx = -1;
  m_pressedIdx = -1;
  m_dirty = true;
 }

 void releaseGpu() {
  shutdown();
  if (m_bmp) { DeleteObject(m_bmp); m_bmp = nullptr; }
  if (m_dc) { DeleteDC(m_dc); m_dc = nullptr; }
  if (m_fTitle) { DeleteObject(m_fTitle); m_fTitle = nullptr; }
  if (m_fBold) { DeleteObject(m_fBold); m_fBold = nullptr; }
  if (m_fReg) { DeleteObject(m_fReg); m_fReg = nullptr; }
  if (m_fSmall) { DeleteObject(m_fSmall); m_fSmall = nullptr; }
  m_bits = nullptr;
  m_mainTex.Reset();
  m_thumbTex.Reset();
  m_ctx.Reset();
  m_dev.Reset();
 }

 template <typename Callback>
 void poll(const State& s, Callback&& onAction) {
  if (!enabled) { if (active()) shutdown(); return; }
  if (!active()) { if (!init()) return; }
  auto* ov = vr::VROverlay();
  if (!ov) return;

  if (s != m_state) {
   m_state = s;
   m_buttons = buildLayout(m_state);
   m_dirty = true;
  }
  if (!ov->IsOverlayVisible(m_main)) return;

  vr::VREvent_t ev{};
  while (ov->PollNextOverlayEvent(m_main, &ev, sizeof(ev))) {
   if (ev.eventType == vr::VREvent_MouseMove) {
    const int px = int(ev.data.mouse.x);
    const int py = kH - int(ev.data.mouse.y);
    const int h = hitTest(m_buttons, px, py);
    if (h != m_hoverIdx) { m_hoverIdx = h; m_dirty = true; }
   } else if (ev.eventType == vr::VREvent_MouseButtonDown) {
    const int px = int(ev.data.mouse.x);
    const int py = kH - int(ev.data.mouse.y);
    m_pressedIdx = hitTest(m_buttons, px, py);
    m_hoverIdx = m_pressedIdx;
    m_dirty = true;
   } else if (ev.eventType == vr::VREvent_MouseButtonUp) {
    const int px = int(ev.data.mouse.x);
    const int py = kH - int(ev.data.mouse.y);
    const int idx = hitTest(m_buttons, px, py);
    const int was = m_pressedIdx;
    m_pressedIdx = -1;
    m_hoverIdx = idx;
    m_dirty = true;
    if (idx >= 0 && idx == was && idx < int(m_buttons.size())) {
     onAction(m_buttons[size_t(idx)].action);
    }
   } else if (ev.eventType == vr::VREvent_OverlayShown) {
    m_dirty = true;
   }
  }

  if (m_dirty) {
   renderMain();
   m_dirty = false;
  }
 }

private:
 vr::VROverlayHandle_t m_main = vr::k_ulOverlayHandleInvalid;
 vr::VROverlayHandle_t m_thumb = vr::k_ulOverlayHandleInvalid;
 Microsoft::WRL::ComPtr<ID3D11Device> m_dev;
 Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_ctx;
 Microsoft::WRL::ComPtr<ID3D11Texture2D> m_mainTex, m_thumbTex;
 HDC m_dc = nullptr;
 HBITMAP m_bmp = nullptr;
 uint32_t* m_bits = nullptr;
 HFONT m_fTitle = nullptr, m_fBold = nullptr, m_fReg = nullptr, m_fSmall = nullptr;
 State m_state{};
 std::vector<Button> m_buttons;
 int m_hoverIdx = -1, m_pressedIdx = -1;
 bool m_dirty = true;

 bool ensureD3D() {
  if (m_dev && m_mainTex && m_thumbTex && m_dc) return true;
  if (!m_dev) {
   D3D_FEATURE_LEVEL fl{};
   HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &m_dev, &fl, &m_ctx);
   if (FAILED(hr)) return false;
  }
  auto makeTex = [&](int w, int h, Microsoft::WRL::ComPtr<ID3D11Texture2D>& out) {
   D3D11_TEXTURE2D_DESC d{};
   d.Width = UINT(w); d.Height = UINT(h); d.MipLevels = 1; d.ArraySize = 1;
   d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
   d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   return SUCCEEDED(m_dev->CreateTexture2D(&d, nullptr, &out));
  };
  if (!m_mainTex && !makeTex(kW, kH, m_mainTex)) return false;
  if (!m_thumbTex && !makeTex(kThumb, kThumb, m_thumbTex)) return false;
  if (!m_dc) {
   m_dc = CreateCompatibleDC(nullptr);
   BITMAPINFO bi{};
   bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
   bi.bmiHeader.biWidth = kW;
   bi.bmiHeader.biHeight = -kH; // top-down BGRA
   bi.bmiHeader.biPlanes = 1;
   bi.bmiHeader.biBitCount = 32;
   bi.bmiHeader.biCompression = BI_RGB;
   void* ptr = nullptr;
   m_bmp = CreateDIBSection(m_dc, &bi, DIB_RGB_COLORS, &ptr, nullptr, 0);
   if (!m_bmp || !ptr) return false;
   m_bits = static_cast<uint32_t*>(ptr);
   SelectObject(m_dc, m_bmp);
   auto mkFont = [](int px, int w) {
    return CreateFontW(-px, 0, 0, 0, w, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
     CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
   };
   m_fTitle = mkFont(28, FW_BOLD);
   m_fBold = mkFont(20, FW_SEMIBOLD);
   m_fReg = mkFont(18, FW_NORMAL);
   m_fSmall = mkFont(15, FW_NORMAL);
  }
  return true;
 }

 static void fillOpaque(uint32_t* pixels, size_t count) {
  for (size_t i = 0; i < count; ++i) pixels[i] |= 0xFF000000u;
 }

 void renderThumbnail() {
  if (!m_thumbTex || m_thumb == vr::k_ulOverlayHandleInvalid) return;
  HDC dc = CreateCompatibleDC(nullptr);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = kThumb;
  bi.bmiHeader.biHeight = -kThumb;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* ptr = nullptr;
  HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &ptr, nullptr, 0);
  if (bmp && ptr) {
   SelectObject(dc, bmp);
   RECT all{0, 0, kThumb, kThumb};
   HBRUSH bg = CreateSolidBrush(RGB(14, 22, 36));
   FillRect(dc, &all, bg); DeleteObject(bg);
   HBRUSH card = CreateSolidBrush(RGB(26, 108, 226));
   HPEN pen = CreatePen(PS_SOLID, 3, RGB(105, 182, 255));
   HGDIOBJ ob = SelectObject(dc, card), op = SelectObject(dc, pen);
   RoundRect(dc, 8, 8, kThumb - 8, kThumb - 8, 22, 22);
   SelectObject(dc, ob); SelectObject(dc, op);
   DeleteObject(card); DeleteObject(pen);
   SetBkMode(dc, TRANSPARENT);
   SetTextColor(dc, RGB(248, 251, 255));
   HFONT f1 = CreateFontW(-34, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
   HFONT f2 = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
   SelectObject(dc, f1);
   RECT r1{0, 22, kThumb, 70}; DrawTextW(dc, L"DLSS", -1, &r1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
   SelectObject(dc, f2);
   SetTextColor(dc, RGB(205, 230, 255));
   RECT r2{0, 68, kThumb, 106}; DrawTextW(dc, L"VRCHAT", -1, &r2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
   DeleteObject(f1); DeleteObject(f2);
   GdiFlush();
   fillOpaque(static_cast<uint32_t*>(ptr), size_t(kThumb) * kThumb);
   m_ctx->UpdateSubresource(m_thumbTex.Get(), 0, nullptr, ptr, UINT(kThumb * 4), 0);
   vr::Texture_t tex{m_thumbTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto};
   vr::VROverlay()->SetOverlayTexture(m_thumb, &tex);
   DeleteObject(bmp);
  }
  DeleteDC(dc);
 }

 void renderMain() {
  if (!m_dc || !m_bits || !m_mainTex) return;
  HDC dc = m_dc;
  RECT all{0, 0, kW, kH};
  HBRUSH bgMain = CreateSolidBrush(RGB(12, 15, 22));
  FillRect(dc, &all, bgMain); DeleteObject(bgMain);

  // Header band
  RECT hdr{0, 0, kW, 78};
  HBRUSH bgHdr = CreateSolidBrush(RGB(18, 25, 38));
  FillRect(dc, &hdr, bgHdr); DeleteObject(bgHdr);
  RECT div{0, 76, kW, 79};
  HBRUSH accent = CreateSolidBrush(RGB(37, 132, 255));
  FillRect(dc, &div, accent); DeleteObject(accent);

  SetBkMode(dc, TRANSPARENT);
  SelectObject(dc, m_fTitle);
  SetTextColor(dc, RGB(105, 178, 255));
  RECT rTitle{24, 12, 340, 46};
  DrawTextW(dc, L"DLSSVRCHAT v1.0", -1, &rTitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

  // Right-side status badge
  wchar_t pill[128]{};
  if (m_state.vrchatRunning && m_state.fps > 1.0)
   swprintf(pill, 128, L"%ls  |  %.0f fps @ %.0f Hz", m_state.mode == 2 ? L"DLSS ON" : L"ORIGINAL", m_state.fps, m_state.hz > 10 ? m_state.hz : 80.0);
  else
   swprintf(pill, 128, L"%ls  |  %ls", m_state.mode == 2 ? L"DLSS ON" : L"ORIGINAL", m_state.vrchatRunning ? L"VRChat Running" : L"VRChat Idle");
  SelectObject(dc, m_fBold);
  SetTextColor(dc, m_state.mode == 2 ? RGB(105, 225, 150) : RGB(210, 220, 236));
  RECT rPill{340, 12, kW - 24, 44};
  DrawTextW(dc, pill, -1, &rPill, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

  SelectObject(dc, m_fSmall);
  SetTextColor(dc, m_state.avatarVerified ? RGB(130, 210, 165) : RGB(240, 195, 110));
  std::wstring sub = !m_state.statusLine.empty() ? m_state.statusLine
   : (m_state.avatarVerified ? L"D4N1 Avatar Carrier Active (OSC connected)" : L"Waiting for D4N1 Avatar — wear a DLSSVRCHAT avatar with OSC enabled");
  RECT rSub{24, 48, kW - 24, 72};
  DrawTextW(dc, sub.c_str(), -1, &rSub, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

  // Section labels & readouts
  auto drawLabel = [&](int x, int y, int w, int h, const wchar_t* text, HFONT f, COLORREF col, UINT fmt = DT_LEFT) {
   SelectObject(dc, f); SetTextColor(dc, col);
   RECT r{x, y, x + w, y + h};
   DrawTextW(dc, text, -1, &r, fmt | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  };
  auto t = d2res::targetNative(m_state.scaleIndex, m_state.panelW, m_state.panelH);
  wchar_t buf[160]{};
  swprintf(buf, 160, L"Resolution / Upscale   (VRChat %dx%d -> Headset %dx%d)", t.eyeW, t.eyeH, m_state.panelW, m_state.panelH);
  drawLabel(24, 170, 752, 24, buf, m_fSmall, RGB(158, 178, 206));
  swprintf(buf, 160, L"%.2fx  Upscale", d2res::kRatio[std::clamp(m_state.scaleIndex, 0, 7)]);
  drawLabel(100, 200, 260, 48, buf, m_fBold, RGB(242, 246, 252), DT_CENTER);

  drawLabel(24, 262, 752, 24, L"Sharpening (RCAS)", m_fSmall, RGB(158, 178, 206));
  swprintf(buf, 160, L"%d%%", m_state.sharpen);
  drawLabel(104, 292, 122, 46, buf, m_fBold, RGB(242, 246, 252), DT_CENTER);

  drawLabel(24, 380, 190, 44, L"Fixed Foveation:", m_fBold, RGB(220, 232, 248));
  swprintf(buf, 160, L"Target: %d fps", m_state.adaptiveTargetFps);
  drawLabel(566, 436, 150, 42, buf, m_fSmall, (m_state.adaptiveFoveate || m_state.adaptiveDensity) ? RGB(242, 246, 252) : RGB(110, 124, 145), DT_CENTER);

  drawLabel(24, 502, 134, 44, L"DLSS Model:", m_fBold, RGB(220, 232, 248));
  drawLabel(330, 562, 446, 40, L"Install / Uninstall & Dev Tools: use Desktop app", m_fSmall, RGB(140, 158, 184), DT_RIGHT);

  // Draw buttons
  for (size_t i = 0; i < m_buttons.size(); ++i) {
   const auto& btn = m_buttons[i];
   const bool hov = int(i) == m_hoverIdx;
   const bool prs = int(i) == m_pressedIdx;
   COLORREF fill = RGB(26, 36, 54), border = RGB(56, 80, 118), fg = RGB(242, 246, 252);
   if (btn.danger) {
    fill = prs ? RGB(110, 38, 44) : (hov ? RGB(88, 34, 40) : RGB(56, 26, 32));
    border = RGB(190, 82, 92);
   } else if (btn.active) {
    fill = prs ? RGB(22, 96, 205) : (hov ? RGB(45, 136, 255) : RGB(28, 114, 236));
    border = RGB(115, 185, 255);
   } else if (prs) {
    fill = RGB(42, 62, 94); border = RGB(96, 168, 255);
   } else if (hov) {
    fill = RGB(35, 50, 76); border = RGB(96, 168, 255);
   }
   HBRUSH br = CreateSolidBrush(fill);
   HPEN pn = CreatePen(PS_SOLID, (btn.active || hov) ? 2 : 1, border);
   HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
   RoundRect(dc, btn.rc.left, btn.rc.top, btn.rc.right, btn.rc.bottom, 10, 10);
   SelectObject(dc, ob); SelectObject(dc, op);
   DeleteObject(br); DeleteObject(pn);
   SelectObject(dc, btn.primary ? m_fBold : m_fReg);
   SetTextColor(dc, fg);
   RECT tr = btn.rc;
   if (prs) { tr.left += 1; tr.top += 1; }
   DrawTextW(dc, btn.label.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }

  GdiFlush();
  fillOpaque(m_bits, size_t(kW) * kH);
  m_ctx->UpdateSubresource(m_mainTex.Get(), 0, nullptr, m_bits, UINT(kW * 4), 0);
  vr::Texture_t tex{m_mainTex.Get(), vr::TextureType_DirectX, vr::ColorSpace_Auto};
  vr::VROverlay()->SetOverlayTexture(m_main, &tex);
 }
};

} // namespace vrov
