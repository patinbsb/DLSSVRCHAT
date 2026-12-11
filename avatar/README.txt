DLSSVRCHAT v1.0 — Avatar Setup Guide (Modular Avatar Drop-In)
=============================================================

DLSSVRCHAT reads camera depth, own-body masks, and mirror metadata from a tiny,
zero-overhead avatar rig toggled automatically over standard VRChat OSC
(parameter: DLSSVRCHATEnabled).

Your original avatar, materials, and animator controllers are NEVER modified on
disk — everything is applied non-destructively at avatar build/upload time via
Modular Avatar + NDMF.

-------------------------------------------------------------------------------
1. Prerequisites (in VRChat Creator Companion)
-------------------------------------------------------------------------------
- Unity 2022.3.22f1 + VRChat Avatar SDK 3.x
- Modular Avatar (install from VRChat Creator Companion / VPM; this
  automatically installs NDMF as well)

-------------------------------------------------------------------------------
2. 3-Step Drop-In Setup (Works on Any Humanoid Avatar)
-------------------------------------------------------------------------------
1. Import `DLSSVRCHAT-Avatar-v1.0.0.unitypackage` into your Unity avatar project
   (double-click it, or Assets -> Import Package -> Custom Package).
2. In Unity's Project window, open `Assets/DLSSVRCHAT/` and drag
   `DLSSVRCHAT Rig.prefab` directly onto the ROOT of your avatar in the Scene
   Hierarchy (the object that has your VRC Avatar Descriptor).
3. Build & Upload your avatar as normal!

That's it. You do NOT need to edit any materials, animator controllers,
expression parameters, or expression menus by hand.

-------------------------------------------------------------------------------
3. What the Drop-In Prefab Does Automatically (Non-Destructive)
-------------------------------------------------------------------------------
- Zero cost when OFF or for other players: all 5 rig objects start disabled and
  only activate locally when `IsLocal == true && DLSSVRCHATEnabled == true`.
- Zero synced parameter memory cost: adds `DLSSVRCHATEnabled` (Bool, Local Only,
  Unsaved, Unsynced) via MA Parameters, plus an optional `DLSSVRCHAT` toggle in
  your Expressions Menu via MA Menu Installer.
- Head-tracked clip-space carrier: attaches cleanly to your avatar's Head bone
  (aligned to your ViewPosition) with a compact 4m bounding box (green bounds).
- Automatic Own-Body Stencil Guard (NDMF build pass): at build/upload time,
  clones your avatar's body/outfit materials in memory (Poiyomi Pro/Toon
  including locked shaders, lilToon including outlines, or any shader exposing
  standard stencil properties) and writes 6-bit stencil magic 180/252 —
  preserving stencil bits 0..1 for anime eye-through-hair effects — so moving
  hands and arms stay trail-free without ever editing your original material
  files.

IMPORTANT — Avatar Shader Note (Own-Body Trails):
  DLSS upscaling works on ANY humanoid avatar, regardless of shader. However,
  automatic own-body trail protection ONLY activates on materials whose shader
  exposes stencil properties (Poiyomi Toon/Pro, lilToon, etc.). If your avatar
  uses Unity Standard, Filamented, or custom shaders without stencil properties,
  those materials are safely skipped during build — DLSS will still run, but
  moving hands/arms may show noticeable motion blur or trails unless you use
  Poiyomi/lilToon or add `Stencil { Ref 180 WriteMask 252 Comp Always Pass
  Replace }` to your custom shader.

-------------------------------------------------------------------------------
4. In VRChat
-------------------------------------------------------------------------------
1. Open your Action Menu -> Options -> OSC -> Enabled (ON).
   (If you updated an existing avatar with a new parameter, click
   Options -> OSC -> Reset Config once so VRChat picks up `DLSSVRCHATEnabled`.)
2. Wear your uploaded avatar.
3. Switch DLSSVRCHAT to `DLSS (Active)` in the desktop app or via the
   `DLSSVRCHAT` tab in your SteamVR Dashboard.

-------------------------------------------------------------------------------
5. Optional Configuration (Inspector on `DLSSVRCHAT Rig`)
-------------------------------------------------------------------------------
Select `DLSSVRCHAT Rig` on your avatar to adjust optional settings:
- Enable Own-Body Stencil Guard (default: ON): patches avatar materials in
  memory during build for trail-free moving hands/arms.
- Exclude Renderers (optional): drag any special prop/overlay renderer here if
  you don't want its material stencil-patched.
- To remove DLSSVRCHAT from an avatar completely, simply delete the
  `DLSSVRCHAT Rig` child object from your avatar in the Scene Hierarchy.
