---
name: bf1vr-dev
description: Architecture invariants, frozen working subsystems, anti-regression rules, and Swarm discipline for Battlefield 1 DX11-to-OpenXR VR development (bf1.exe).
---

# BF1VR Development Skill (`bf1vr-dev`)

## 1. Frozen Working Features (DO NOT REFACTOR)
- **Theater Mode & Laser Cursor (`src/vr/openxr_bridge.cpp`, `src/vr/xr_input.cpp`)**:
  - Renders mono game backbuffer onto slice 0 of `m_swapchain` as `XrCompositionLayerQuad` (`XR_EYE_VISIBILITY_BOTH`, `m_localSpace`), default `theaterDistance = 2.5f`, `theaterWidth = 3.0f`, `quadH = theaterWidth * (scHeight / scWidth)`.
  - `ComputeQuadPoseAheadLocked` / `UpdateTheaterPoseLocked`: extracts upright horizontal yaw (`atan2(-fwdX, -fwdZ)` from quaternion `-Z` axis), keeping quad roll/pitch level at HMD eye height `headPose.position.y`. Must auto-recenter on first valid `xrLocateSpace(m_viewSpace, m_localSpace)` frame (never leave at `IdentityPose()` floor `y=0`).
  - `RaycastTheaterQuad` (`xr_input.cpp`): intersects right-hand aim ray (`-rayZ`) with `m_theaterPose` plane -> `(u, v)` -> `ClientToScreen` + `SetCursorPos` + 32x32 alpha-blended cursor `XrCompositionLayerQuad` (`0.02m` in front of quad). Works reliably for menus, server browser, and deploy map.
- **DXGI Proxy & D3D11 Render-Thread Submission (`src/proxy/dxgi_thunks.asm`, `src/hook/dx11_hook.cpp`, `src/vr/openxr_bridge.cpp`)**:
  - Exact 20 `System32\dxgi.dll` exports/ordinals, static `/MT` CRT + static OpenXR loader (`single-file dxgi.dll`).
  - Waiter Thread ONLY calls `xrWaitFrame` + `xrLocateViews`; Render Thread (`OnPresent`) owns `xrBeginFrame`, `CopySubresourceRegion`, and `xrEndFrame` under `ID3D10Multithread::SetMultithreadProtected(TRUE)`. Proven 214,500+ frames with 0 device removals.

## 2. Hard Invariants & "Never Do This"
- **NEVER guess or fabricate BF1 memory offsets**: Every RVA/offset/prologue in `bf1_offsets.h` must be empirically proven in `bf1_mem.exe` or live pipe (`TimeDateStamp == 0x5B92A7FA` + 16-byte prologue check before `MH_CreateHook`). Tag unproven offsets `[NOT_VERIFIED]` and omit them.
- **NEVER switch background to Theater when opening `VrSettingsPanel` in 3D Stereo**: Keep `projLayer` (`layers[0]`) and `CameraHook` active so both eyes receive live stereo frames (preventing frozen-eye rivalry) and FOV/IPD sliders preview live in 3D; overlay `panelLayer` (`layers[1]`, `1.85m`) + `cursorLayer` (`layers[2]`) while suppressing soldier inputs + arming `ArmTriggerReleaseGate()` (`rightTrigger < 0.20f` + `0.15s`) on close.
- **NEVER bind `/input/menu/click` (`left_menu`)**: SteamVR captures it and stalls framerate. Keep conflict-free combos (`BothGrips` -> Panel, `LeftGrip+Y` -> Mode, `BothSticks` -> Recenter) and 80ms timed holds for weapon keys (`1..4`).
- **NEVER use `DWMWA_CLOAK` or allow Exclusive Fullscreen / IME**: `DWMWA_CLOAK` breaks `SendInput` (clear backbuffer RTV post-OpenXR copy instead). Always intercept `SetFullscreenState(TRUE)` -> Borderless Windowed, and call `ImmAssociateContext(hwnd, nullptr)` ONLY inside `HookedWndProc` (UI thread).
- **NEVER enter 3D Stereo on server-join intro or ignore TAA/SafeArea**: Require `m_sawDeployOverview` (`unpatched fovY ≈ 55°`) before deploy-swoop transition into 3D, and return smoothly to Theater on death (`unpatched fovY < 56°` without ADS) or skip-death sky swoop (`vel > 28 m/s`). Always read **unpatched** `mainRv` for Head-Aim and state detection. Keep `UI View Scale` (`xrFov`) decoupled from `3D Game FOV` (`eyeProj`), and neutralize TAA (`AntiAliasingPost 3`) cross-eye ghosting + lockstep Render-Thread AFR parity (`1:1` with `Present`).

## 3. Swarm Team & Discipline
- **Coordinator**: Orchestrates Phase-Gates only; NEVER writes C++/CMake/ASM/Python code directly.
- **`re-researcher`**: Strictly read-only analysis on `scratch\bf1_mem.exe`; outputs exact RVAs/prologues or `[NOT_VERIFIED]`.
- **`cpp-vr-engineer`**: Sole code author & Release x64 builder (`/MT`, `/utf-8`).
- **`verifier`**: Strictly read-only adversarial auditor; verifies `dumpbin /EXPORTS` (20 exports) & `/DEPENDENTS` (static CRT), runs `bf1_vr_math_test.exe`, `bf1_vr_input_test.exe`, `bf1_vr_panel_test.exe`, and `bf1_vr_smoke_test.exe` (`ExitCode=0`).
- **Log & File Hygiene**: NEVER read `.log` files in full (tail last 50 lines max). NEVER create, edit, or delete any file inside `E:\ProgramFiles\Games\Battlefield 1` or `C:\Users\fengl\Documents\Battlefield 1`.