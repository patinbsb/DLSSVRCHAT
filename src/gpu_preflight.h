// Pre-flight hardware & safety checks for DLSSVRCHAT v1.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <string>

namespace preflight {

struct GpuInfo {
 bool found = false;
 bool isNvidia = false;
 bool isRtx = false;
 uint32_t vendorId = 0;
 uint32_t deviceId = 0;
 std::wstring name;
};

inline std::wstring toUpperW(std::wstring s) {
 for (auto& c : s) c = wchar_t(towupper(c));
 return s;
}

inline GpuInfo detectGpu() {
 GpuInfo info;
 Microsoft::WRL::ComPtr<IDXGIFactory1> fac;
 if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) return info;
 Microsoft::WRL::ComPtr<IDXGIAdapter1> ad;
 for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; ++i) {
  DXGI_ADAPTER_DESC1 desc{};
  if (SUCCEEDED(ad->GetDesc1(&desc))) {
   if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { ad.Reset(); continue; }
   const bool nv = desc.VendorId == 0x10DE;
   const std::wstring up = toUpperW(desc.Description);
   const bool rtx = nv && (up.find(L"RTX") != std::wstring::npos || up.find(L"TITAN") != std::wstring::npos);
   if (!info.found || (rtx && !info.isRtx) || (nv && !info.isNvidia)) {
    info.found = true;
    info.isNvidia = nv;
    info.isRtx = rtx;
    info.vendorId = desc.VendorId;
    info.deviceId = desc.DeviceId;
    info.name = desc.Description;
   }
  }
  ad.Reset();
 }
 return info;
}

inline bool isTempPath(const std::wstring& path) {
 wchar_t tmp[MAX_PATH]{};
 DWORD n = GetTempPathW(MAX_PATH, tmp);
 if (n == 0 || n >= MAX_PATH) return false;
 std::wstring a = toUpperW(path), b = toUpperW(std::wstring(tmp, n));
 while (!b.empty() && (b.back() == L'\\' || b.back() == L'/')) b.pop_back();
 return !b.empty() && a.rfind(b, 0) == 0;
}

inline bool isSafeModeActive(const std::wstring& stateFolder) {
 const std::wstring p = stateFolder + L"\\boot-guard.txt";
 return GetPrivateProfileIntW(L"guard", L"safeMode", 0, p.c_str()) != 0;
}

inline void clearSafeMode(const std::wstring& stateFolder) {
 const std::wstring p = stateFolder + L"\\boot-guard.txt";
 DeleteFileW(p.c_str());
}

} // namespace preflight
