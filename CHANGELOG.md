# Changelog

## v1.0.0 (`dlssflow4-12`) — Initial Public Release

- **Core D4N1 DLSS Pipeline:** Full-resolution foveated D4N1 carrier decode, NVIDIA DLSS Super Resolution (Preset M/L/K/J/E), Halton(5,7) pose-jitter + exact display un-jitter, smart own-body current-frame fallback, depth-only motion bias (zero static sparkle), two-regime world mirror guard, `ReferenceOverlayMask` Personal Mirror & UI guard, and 65% default RCAS sharpening.
- **Clean End-User UI:** Removed experimental/dev-only switches (ML restoration, DLSS 5, hardware NvOF, stereo fill, dev benchmark/clip harnesses) and consolidated diagnostics, debug views, and left-eye MP4 recording into a collapsed **Developer & Debug Tools** dropdown.
- **Native SteamVR Dashboard Overlay:** Built-in `DLSSVRCHAT` tab inside the SteamVR Dashboard for in-VR DLSS toggling and quality adjustments.
- **Hardened SteamVR Safety:** Permanent driver/backup storage under `%LOCALAPPDATA%\DLSSVRCHAT\`, pre-flight RTX GPU & temp-folder guards, 2-crash Safe-Mode passthrough guard in `dxgi.dll`, non-destructive default refresh-rate handling, and standalone `Revert-DLSSVRCHAT.bat`.
- **OSC:** Sends `DLSSVRCHATEnabled` (plus legacy `DLSSFLOW3Enabled` for backward compatibility with existing D4N1 avatars).
