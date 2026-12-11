# Third-Party Notices & Licenses

DLSSVRCHAT's own source code is released under the **MIT License** (`LICENSE`).
This software also incorporates or redistributes the following third-party components, each governed by its own license terms:

---

## 1. NVIDIA DLSS / RTX SDK (`nvngx_dlss.dll`)
- **License:** NVIDIA RTX SDKs License — proprietary, **NOT** covered by the MIT License (full text in `licenses/NVIDIA-DLSS.txt`).
- **Required Notice:** *"This software contains source code provided by NVIDIA Corporation."*
- **Scope:**
  - The NVIDIA DLSS SDK headers and static import library (`nvsdk_ngx*.h`, `nvsdk_ngx_s.lib`) are **not** included in the MIT source repository; developers building from source fetch them directly from NVIDIA's official [`NVIDIA/DLSS`](https://github.com/NVIDIA/DLSS) repository under NVIDIA's license terms.
  - Pre-built GitHub release archives bundle `nvngx_dlss.dll` solely in compiled object form as incorporated into DLSSVRCHAT pursuant to Section 1(c) and Section 2 of `licenses/NVIDIA-DLSS.txt`. Use and redistribution of `nvngx_dlss.dll` remain strictly subject to `licenses/NVIDIA-DLSS.txt`.
- **No Endorsement:** DLSSVRCHAT is an independent open-source project and is **not** sponsored, endorsed, or affiliated with NVIDIA Corporation. NVIDIA, GeForce RTX, and DLSS are trademarks or registered trademarks of NVIDIA Corporation.

---

## 2. vrupscale (`fork/` — `dxgi.dll`)
- **License:** MIT License (`licenses/vrupscale.txt`).
- **Copyright:** Copyright (c) 2026 vrupscale contributors.
- DLSSVRCHAT includes a modified fork of `vrupscale` for D3D11 SteamVR compositor integration and adds a 2-crash Safe-Mode Guard.

---

## 3. Valve OpenVR SDK (`openvr_api.dll`, `openvr.h`, `openvr_driver.h`)
- **License:** BSD-3-Clause License (`licenses/OpenVR.txt`).
- **Copyright:** Copyright (c) 2015, Valve Corporation.

---

## 4. MinHook (`fork/third_party/minhook/`)
- **License:** BSD-2-Clause License (`licenses/MinHook.txt`).
- **Copyright:** Copyright (c) 2009–2017 Tsuda Kageyu.

---

## 5. AMD FidelityFX FSR 1 (`fork/third_party/ffx/`)
- **License:** MIT License (`fork/third_party/ffx/LICENSE.txt`).
- **Copyright:** Copyright (c) 2021 Advanced Micro Devices, Inc.
- Retained inside the `vrupscale` compositor fork for upstream build compatibility.
