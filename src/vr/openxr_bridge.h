#pragma once

#include "core/config.h"
#include "game/bf1_camera.h"
#include "game/bf1_weapon_vr.h"
#include "stereo/stereo_math.h"
#include "ui/vr_panel.h"
#include "ui/theater_overlay.h"
#include "vr/xr_input.h"

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#ifndef XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D11
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace bf1vr {

enum class VRMode : int {
    Theater = 0,
    Projection = 1,
};

struct StereoHeadSample {
    bool valid = false;
    Quat eyeOri[2]{};
    Vec3 eyePos[2]{};
    StereoFov eyeFov[2]{};
    XrPosef rawPose[2]{};
    XrVector3f rawMidPos{};
    XrFovf rawFov[2]{};
    uint64_t seq = 0;
};

struct RenderedEyeSample {
    int eyeIndex = 0;
    XrPosef pose{};
    XrVector3f midPos{};
    XrFovf fov{};
    uint64_t seq = 0;
};

class OpenXRBridge {
public:
    static OpenXRBridge& Instance();

    bool TryInit(ID3D11Device* device, const Config& cfg);
    void TryInitAsync(ID3D11Device* device, const Config& cfg);
    void Shutdown();

    bool IsInitialized() const { return m_initialized.load(std::memory_order_acquire); }
    bool IsInitInProgress() const { return m_initInProgress.load(std::memory_order_acquire); }
    bool IsSessionRunning() const { return m_sessionRunning.load(std::memory_order_acquire); }

    void SetMode(VRMode mode);
    VRMode ToggleMode();
    VRMode GetMode() const { return m_mode.load(std::memory_order_acquire); }
    void NotifyManualModeSwitch();

    bool TogglePanel();
    bool IsPanelOpen() const { return m_panel.IsOpen(); }

    void Recenter(float theaterDistance);

    void OnBeforeResize();
    bool OnPresent(IDXGISwapChain* swapChain, const Config& cfg);

    bool GetLatestHeadSample(StereoHeadSample& out) const;
    void PushRenderedEyeSample(const RenderedEyeSample& sample);
    bool PopRenderedEyeSample(RenderedEyeSample& out, int maxDepth);
    void ClearRenderedEyeQueue();
    size_t GetEyeQueueDepth() const;

    std::string GetStatusSummary() const;
    std::string GetStereoStatusSummary() const;
    std::string GetPerfSummary() const;

private:
    OpenXRBridge() = default;
    ~OpenXRBridge() = default;
    OpenXRBridge(const OpenXRBridge&) = delete;
    OpenXRBridge& operator=(const OpenXRBridge&) = delete;

    static DWORD WINAPI WaiterThreadProc(LPVOID param);
    void RunWaiterLoop();

    void PollEventsLocked();
    void SetModeLocked(VRMode mode);
    VRMode ToggleModeLocked();
    void DestroySwapchainLocked();
    void DestroyTheaterSwapchainLocked();
    void DestroyCursorSwapchainLocked();
    void DestroyPanelSwapchainLocked();
    void DestroyTheaterUiSwapchainsLocked();
    void DestroyBlitResourcesLocked();
    void ReleaseBackBufferResolveLocked();
    void DestroyOpenXRLocked();
    void ResetStereoSubmissionStateLocked();
    bool EnsureSwapchainLocked(const D3D11_TEXTURE2D_DESC& bbDesc);
    bool EnsureTheaterSwapchainLocked(
        const D3D11_TEXTURE2D_DESC& bbDesc,
        float settledDist,
        float baseQuadH,
        float quadAspect,
        bool allowResize);
    bool EnsureBlitResourcesLocked();
    bool BlitBackBufferToTargetLocked(
        ID3D11Texture2D* backBuffer,
        const D3D11_TEXTURE2D_DESC& bbDesc,
        DXGI_FORMAT targetScFormat,
        ID3D11RenderTargetView* rtvDefault,
        ID3D11RenderTargetView* rtvUnorm,
        UINT targetW,
        UINT targetH);
    bool BlitBackBufferToEyeLocked(
        ID3D11Texture2D* backBuffer,
        const D3D11_TEXTURE2D_DESC& bbDesc,
        int eyeIndex);
    bool EnsureCursorSwapchainLocked();
    bool EnsurePanelSwapchainLocked();
    bool EnsureTheaterUiSwapchainsLocked();
    void ResetKeyboardDefaultPoseLocked();
    XrPosef ComputeKeyboardPoseFromRayLocked(const ControllerState& ctrlState, const XrPosef& headPose) const;
    DXGI_FORMAT ChooseSwapchainFormatLocked(DXGI_FORMAT bbFormat) const;
    void UpdateTheaterPoseLocked(float theaterDistance, const XrPosef& headPose);
    XrPosef ComputeQuadPoseAheadLocked(float distance, const XrPosef& headPose) const;
    void DispatchPanelAction(PanelAction action, const Config& cfg);
    void PublishHeadSampleFromViewsLocked(const XrView views[2]);
    bool TryGetCurrentHeadPoseLocked(XrPosef& outPose) const;
    XrPosef GetCurrentHeadPoseLocked() const;

    mutable std::mutex m_xrMutex;
    mutable std::mutex m_sampleMutex;
    std::condition_variable m_waiterCv;

    std::atomic<bool> m_initialized{false};
    std::atomic<bool> m_initInProgress{false};
    std::atomic<bool> m_stopInit{false};
    std::atomic<bool> m_sessionRunning{false};
    std::atomic<bool> m_stopWaiter{false};
    std::atomic<VRMode> m_mode{VRMode::Theater};

    HANDLE m_waiterThread = nullptr;
    HANDLE m_initThread = nullptr;

    XrInstance m_instance = XR_NULL_HANDLE;
    XrSystemId m_systemId = XR_NULL_SYSTEM_ID;
    XrSession m_session = XR_NULL_HANDLE;
    XrSpace m_localSpace = XR_NULL_HANDLE;
    XrSpace m_viewSpace = XR_NULL_HANDLE;
    XrSessionState m_sessionState = XR_SESSION_STATE_UNKNOWN;

    std::string m_systemName;
    uint32_t m_recWidth = 0;
    uint32_t m_recHeight = 0;
    uint32_t m_maxLayerCount = 1;
    std::vector<int64_t> m_supportedFormats;

    XrSwapchain m_swapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> m_swapchainImages;
    UINT m_scWidth = 0;
    UINT m_scHeight = 0;
    DXGI_FORMAT m_scFormat = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT m_bbFormat = DXGI_FORMAT_UNKNOWN;
    UINT m_bbSampleCount = 0;

    XrSwapchain m_theaterSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> m_theaterImages;
    UINT m_theaterScWidth = 0;
    UINT m_theaterScHeight = 0;
    DXGI_FORMAT m_theaterScFormat = DXGI_FORMAT_UNKNOWN;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_theaterTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_theaterRtv;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_theaterRtvUnorm;
    int m_theaterResTier = -1;
    bool m_theaterTexValid = false;

    XrSwapchain m_cursorSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> m_cursorImages;
    bool m_cursorUploaded = false;

    VrSettingsPanel m_panel;
    XrSwapchain m_panelSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> m_panelImages;
    XrPosef m_panelPose{};
    bool m_prevPanelTrigger = false;

    // Stage A: 巨幕左侧圆形快捷键列（128x640）与可收起可拖拽悬浮英文键盘（512x208）
    TheaterOverlayUI m_theaterUi;
    XrSwapchain m_dockSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> m_dockImages;
    XrSwapchain m_kbdSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> m_kbdImages;
    XrPosef m_dockPose{};
    XrPosef m_kbdPose{};
    bool m_kbdCustomPlaced = false;
    bool m_kbdDragging = false;
    bool m_kbdDragByGrip = false;
    float m_kbdDragDist = 1.25f;
    bool m_prevDockTrigger = false;
    bool m_prevKbdTrigger = false;
    bool m_prevKbdGrip = false;

    bool m_initialRecenterDone = false;
    bool m_pendingAutoRecenter = false;
    bool m_seatedUniverseSettled = false;
    bool m_hasPrevTrackedHeadPos = false;
    XrVector3f m_prevTrackedHeadPos{};
    float m_sessionRunningElapsedSec = 0.0f;
    bool m_glideActive = false;
    bool m_glideToProjection = false;
    float m_glideElapsed = 0.0f;
    float m_glideDuration = 0.40f;
    float m_glideStartDist = 2.5f;
    float m_glideEndDist = 0.45f;
    float m_activeTheaterDist = 2.5f;

    DeployModeStateMachine m_deploySm;
    WeaponVrSolver m_weaponSolver;
    uint64_t m_lastFgAttemptMs = 0;

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_eyeTex[2];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_eyeRtv[2];
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_eyeRtvUnorm[2];
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_resolveTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_resolveSrv;
    UINT m_resolveWidth = 0;
    UINT m_resolveHeight = 0;
    DXGI_FORMAT m_resolveFormat = DXGI_FORMAT_UNKNOWN;
    UINT m_lastBbWidth = 0;
    UINT m_lastBbHeight = 0;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_blitVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_blitPs;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_blitSampler;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_blitRasterState;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_blitDepthState;
    bool m_blitInitFailed = false;

    XrInput m_input;

    bool m_frameReady = false;
    bool m_readyShouldRender = false;
    XrTime m_readyDisplayTime = 0;
    XrView m_readyViews[2]{};
    bool m_readyViewsValid = false;

    XrPosef m_theaterPose{};
    float m_theaterDistance = 2.5f;
    Vec3 m_recenterPos{};
    float m_recenterYaw = 0.0f;

    StereoHeadSample m_headSample{};
    uint64_t m_headSeq = 0;
    std::deque<RenderedEyeSample> m_eyeQueue;

    XrPosef m_eyeTexPose[2]{};
    XrVector3f m_eyeTexMidPos[2]{};
    XrFovf m_eyeTexFov[2]{};
    bool m_eyeTexValid[2]{false, false};
    XrPosef m_submittedEyePose[2]{};
    XrVector3f m_submittedMidPos[2]{};
    XrFovf m_submittedEyeFov[2]{};
    bool m_sliceSubmitted[2]{false, false};

    uint64_t m_submittedFrames = 0;
    uint64_t m_hiddenFrames = 0;
    uint64_t m_errorCount = 0;
    double m_accumCopyMs = 0.0;
    double m_accumEndFrameMs = 0.0;
    double m_lastFps = 0.0;
    LARGE_INTEGER m_statsStartQpc{};
    LARGE_INTEGER m_lastInputQpc{};
    uint64_t m_lastErrLogMs = 0;
    uint64_t m_lastDevRemovedLogMs = 0;
};

} // namespace bf1vr
