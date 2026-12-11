# DLSSVRCHAT v1.0

> [!CAUTION]
> **USE AT YOUR OWN RISK — READ BEFORE DOWNLOADING OR INSTALLING**
>
> 1. **TESTED ON VALVE INDEX ONLY:** This software has been tested **ONLY on a Valve Index (80 Hz, NVIDIA RTX 3080)**. It is built for native SteamVR / OpenVR Direct3D 11 PCVR headsets. Other SteamVR headsets (HTC Vive, Vive Pro, Bigscreen Beyond, etc.) are **untested**. Quest/Pico streaming (Steam Link / ALVR / Virtual Desktop) is **untested**, and Oculus Runtime, Virtual Desktop **VDXR**, Standalone Quest, AMD/Intel/GTX GPUs, and Linux/Proton are **unsupported**.
> 2. **WAIVER OF RESPONSIBILITY / NO WARRANTY:** This software modifies your SteamVR installation by placing a DXGI proxy (`dxgi.dll`) into `SteamVR\bin\win64\` and registering an OpenVR pose-jitter driver. It is provided **"AS IS"**, without warranty of any kind, express or implied. **The author and contributors accept NO responsibility or liability whatsoever** for anything this software does to your PC, SteamVR installation, graphics driver, VRChat, or data — including crashes, broken SteamVR setups, system instability, or any direct or indirect damages. **Install and use entirely at your own risk.**
> 3. **NO CERTAINTY ABOUT EASY ANTI-CHEAT (EAC) OR VRCHAT:** Although DLSSVRCHAT is engineered to run solely inside SteamVR (`vrcompositor.exe` / `vrserver.exe`) and communicate with your avatar only through standard VRChat OSC (`UDP 127.0.0.1:9000`) with zero VRChat hooks, memory reads, DLL injection, or VRChat file modifications, **there is NO guarantee or certainty regarding how Easy Anti-Cheat (EAC) or VRChat will treat this tool now or after future updates.** Neither the author nor this project can guarantee you will not be kicked, flagged, or banned. **You use it at your own risk.**

Real-time **NVIDIA DLSS Super Resolution** for **VRChat in SteamVR**, running inside SteamVR's compositor (`vrcompositor.exe`) and paired with a non-destructive Modular Avatar D4N1 depth/class carrier toggled over VRChat OSC (`DLSSVRCHATEnabled`).

---

## Hardware & Software Compatibility

- **Tested Hardware:** Tested **ONLY on Valve Index** (80 Hz, 2016×2240 per eye, RTX 3080, Windows 11).
- **Target Headset Family:** Native SteamVR / OpenVR PCVR headsets driven directly by SteamVR's `vrcompositor.exe` on Direct3D 11 (Valve Index; other native SteamVR headsets like Vive / Bigscreen Beyond are **untested**).
- **Unsupported / Untested Setups:**
  - **Meta Quest / Pico / Standalone streaming:** **Does NOT work** on Oculus/Meta PC Runtime, Standalone VRChat, or Virtual Desktop **VDXR** mode (`vrcompositor.exe` is bypassed). Steam Link / ALVR / Virtual Desktop (SteamVR mode) are **untested**.
  - **AMD / Intel / GTX GPUs:** **Unsupported.** Requires an **NVIDIA GeForce RTX 20-series or newer** GPU with recent drivers (supporting DLSS Transformer Preset M).
  - **Linux / Proton:** **Unsupported** (Windows 10/11 64-bit Direct3D 11 only).
- **D4N1 Avatar Required:** DLSS activates only while wearing an avatar equipped with the included Modular Avatar `DLSSVRCHAT Rig` prefab with OSC enabled in VRChat. Without one, SteamVR passes through VRChat's original image untouched.
- **Avatar Shaders & Own-Body Stencil Note:** DLSS upscaling works on **any** humanoid avatar, but automatic **own-body trail protection** (keeping moving hands/arms crisp and trail-free) requires shaders with stencil properties — **Poiyomi** (Toon/Pro, including locked shaders), **lilToon** (including outlines), or similar. Avatars using Unity `Standard`, `Filamented`, or custom shaders without stencil properties are safely skipped during build: DLSS still upscales normally, but your own moving hands/body may show trails/smear unless those materials use Poiyomi/lilToon (or manually write `Stencil { Ref 180 WriteMask 252 Comp Always Pass Replace }`).

---

## Features in v1.0

- **NVIDIA DLSS (Transformer Preset M / L / K / J or CNN E)** with automatic 2.0x VRChat resolution lowering (and automatic restoration of your SteamVR resolution on Original, VRChat exit, app exit, or uninstall).
- **Sub-pixel Pose Jitter & Exact Display Un-Jitter** (`Halton(5,7)` per display tick, automatically paused when the SteamVR Dashboard is open).
- **Clean Mirror & Personal Mirror Handling:** Two-regime mirror reflection guard + `ReferenceOverlayMask` Personal Mirror & UI guard (eliminates double-image trails and judder with zero frame mixing).
- **Smart Own-Body Handling & Depth-Only Motion Bias:** Keeps 2x DLSS sharpness when still while switching cleanly to the current frame when hands/body move; zero static sparkle.
- **Fixed & Adaptive Foveation / Density** + **RCAS Sharpening** (default 65%).
- **Native SteamVR Dashboard Overlay:** Toggle DLSS on/off and adjust upscale, sharpening, foveation, adaptive settings, and DLSS preset directly inside VR.
- **Hardened SteamVR Safety:**
  - Refuses installation from temporary unextracted archive folders or on non-RTX GPUs.
  - Refuses to overwrite foreign `dxgi.dll` mods (such as ReShade or `vrupscale`).
  - Installs driver & backups into permanent `%LOCALAPPDATA%\DLSSVRCHAT\` so moving or deleting the downloaded folder never breaks SteamVR.
  - **2-Crash Safe-Mode Guard:** If `vrcompositor.exe` aborts twice within 90 s during startup, the next launch automatically bypasses all hooks and boots pure unmodified SteamVR.
  - **One-Click Uninstall & Emergency `Revert-DLSSVRCHAT.bat`** restores SteamVR to 100% stock.

---

## Quick Start

1. **Extract the Release ZIP** to a normal folder (for example `C:\Tools\DLSSVRCHAT\`). Do **not** run directly from inside a ZIP viewer.
2. **Add the Drop-In Avatar Package (once per avatar):**
   - In VRChat Creator Companion, make sure **Modular Avatar** is installed in your avatar Unity project.
   - Import `DLSSVRCHAT-Avatar-v1.0.0.unitypackage` (from the Release or `avatar/` folder).
   - Drag `Assets/DLSSVRCHAT/DLSSVRCHAT Rig.prefab` onto the root of your avatar in the Unity Hierarchy and upload. *(Non-destructive: original materials and animators are never edited; zero synced parameter bits used.)*
3. **Close SteamVR and VRChat**, run `DLSSVRCHAT.exe`, and click **Install into SteamVR**.
   - *(Valve Index users: optionally check "Set Valve Index refresh rate to 80 Hz on Install" — leave unchecked for other headsets.)*
4. **Start SteamVR and VRChat**, enable **OSC** in your VRChat Action Menu (`Options → OSC → Enabled`), wear your uploaded avatar, and switch `DLSSVRCHAT` to **DLSS (Active)** (either on desktop or from the **DLSSVRCHAT** tab in your SteamVR Dashboard).

---

## How SteamVR Updates Affect DLSSVRCHAT

DLSSVRCHAT **never modifies or overwrites any stock SteamVR file** — it installs only side-by-side helper files into `SteamVR\bin\win64\` and registers an external OpenVR driver in `%LOCALAPPDATA%\DLSSVRCHAT\`.

- **Normal SteamVR updates:** Steam updates SteamVR's own binaries and leaves side-by-side files untouched, so DLSSVRCHAT normally keeps working without needing a reinstall.
- **Steam "Verify Integrity of Tool Files" or SteamVR reinstall:** Steam removes extra files cleanly and returns SteamVR to stock. Just close SteamVR, open `DLSSVRCHAT.exe`, click **Uninstall / Revert** (if status reports partial files), and click **Install into SteamVR** again.
- **If a major future SteamVR update breaks compositor compatibility:** The built-in **2-Crash Safe-Mode Guard** automatically switches `dxgi.dll` to pure passthrough after two startup crashes within 90 seconds, so SteamVR always boots cleanly and you can click **Uninstall / Revert** (or run `Revert-DLSSVRCHAT.bat`).

---

## Uninstalling / Emergency Revert

- **Normal:** Close SteamVR and VRChat, open `DLSSVRCHAT.exe`, and click **Uninstall / Revert**.
- **Emergency (if the app was deleted or won't open):** Close SteamVR and double-click `Revert-DLSSVRCHAT.bat` (also kept permanently in `%LOCALAPPDATA%\DLSSVRCHAT\Revert-DLSSVRCHAT.bat`).
- **Manual fallback:** Delete `dxgi.dll`, `dlssflow3_bridge.dll`, `nvngx_dlss.dll`, `dlssflow3.ini`, and `dlssflow3-install.json` from `SteamVR\bin\win64\`, and unregister `%LOCALAPPDATA%\DLSSVRCHAT\driver\dlssflow3jitter` via `vrpathreg.exe removedriver`.

---

## Building From Source

### Prerequisites
- Windows 10/11 64-bit, Visual Studio 2022 (C++ Desktop workload) + Windows 10/11 SDK (`fxc.exe`)
- CMake 3.21+
- MinGW-w64 (`x86_64-w64-mingw32-gcc` / `g++`, only needed if rebuilding `fork/dxgi.dll`)
- Official NVIDIA DLSS SDK ([`NVIDIA/DLSS`](https://github.com/NVIDIA/DLSS)) placed in `third_party/dlss` (or passed via `-DDLSS_ROOT=...`)
- Official Valve OpenVR SDK ([`ValveSoftware/openvr`](https://github.com/ValveSoftware/openvr)) placed in `third_party/openvr` (or passed via `-DOPENVR_ROOT=...`)

### Build Steps
```powershell
# Optional: rebuild dxgi.dll fork
powershell -ExecutionPolicy Bypass -File fork/Build.ps1
Copy-Item fork/build/dxgi.dll files/dxgi.dll -Force

# Copy nvngx_dlss.dll from your local NVIDIA/DLSS SDK into files/nvngx_dlss.dll
# Configure & build bridge, launcher + VR overlay, jitter driver, and tests
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DDLSS_ROOT="path/to/DLSS" -DOPENVR_ROOT="path/to/openvr"
cmake --build build --config Release --parallel 8
```

---

## License & Attribution

DLSSVRCHAT source code is licensed under the **MIT License** (`LICENSE`).
Third-party libraries and NVIDIA DLSS runtime terms are documented in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
*"This software contains source code provided by NVIDIA Corporation."*
