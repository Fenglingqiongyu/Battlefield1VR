#pragma once

#include <cstdint>

namespace bf1vr {

/// Runs on the delayed worker thread started from DllMain.
/// Checks TargetProcess, waits for D3D11 + visible window, installs MinHook,
/// starts the local research ControlPipe, and waits for safe-unload signal.
void RunDelayedInitAndControlLoop();

/// Signals safe unload if needed and waits for hooks to be removed.
/// Must NOT be called when DLL_PROCESS_DETACH has lpvReserved != nullptr.
void RequestSafeUnloadAndWait();

uint64_t GetPresentCallCount();
uint64_t GetResizeCallCount();

bool SetLiveIpdMeters(float ipdMeters, bool fromDevice = false);
void SetLiveUseDeviceIpd(bool useDevice);
bool GetLiveUseDeviceIpd();
void SetLive6DoF(bool enable6DoF);
float GetLiveIpdMeters();
bool GetLive6DoF();
bool GetLiveOverrideFov();
bool SaveLiveConfig();

void SetLiveStereoFovDeg(float deg);
float GetLiveStereoFovDeg();
void SetLiveFovScale(float scale);
float GetLiveFovScale();
void SetLiveProjectionFovScale(float scale);
float GetLiveProjectionFovScale();
void SetLivePoseQueueDepth(int depth);
int GetLivePoseQueueDepth();
void SetLiveSnapTurn(bool snap);
bool GetLiveSnapTurn();
void SetLiveTurnSpeed(float speed);
float GetLiveTurnSpeed();
bool GetLiveInfantryControls();

void SetLiveHeadAim(bool enable);
bool GetLiveHeadAim();
void SetLiveSnapTurnAngle(float deg);
float GetLiveSnapTurnAngle();
void SetLiveSmoothTurnDeg(float degPerSec);
float GetLiveSmoothTurnDeg();
void SetLiveDesktopCloak(bool cloak);
bool GetLiveDesktopCloak();
void SetLiveAutoSwitchDeploy(bool enable);
bool GetLiveAutoSwitchDeploy();
bool GetLiveDisableTaa();
void SetLiveDisableTaa(bool enabled);
float GetLiveHudSafeArea();
void SetLiveHudSafeArea(float safeArea);
float GetLiveTheaterDistance();
void SetLiveTheaterDistance(float distMeters);
bool GetLiveAfrStereo();
void SetLiveAfrStereo(bool enabled);

} // namespace bf1vr
