#include "hook/dx11_hook.h"
#include "control/control_pipe.h"
#include "core/config.h"
#include "core/logger.h"
#include "game/bf1_camera.h"
#include "game/bf1_camera_hook.h"
#include "game/bf1_skeleton_ik.h"
#include "game/bf1_weapon_vr.h"
#include "hook/swap_chain_size.h"
#include "hook/window_focus.h"
#include "input/infantry_controls.h"
#include "vr/openxr_bridge.h"

#include <MinHook.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <Windows.h>
#include <atomic>
#include <cstdint>

namespace bf1vr {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

PresentFn g_origPresent = nullptr;
ResizeBuffersFn g_origResizeBuffers = nullptr;
void* g_presentTarget = nullptr;
void* g_resizeBuffersTarget = nullptr;

Config g_cfg{};
std::atomic<int32_t> g_inHookCount{0};
std::atomic<bool> g_unloading{false};
std::atomic<bool> g_vrEnabled{false};
std::atomic<bool> g_vrCleanedUp{false};
std::atomic<bool> g_hooksInstalled{false};
std::atomic<bool> g_firstPresentLogged{false};
std::atomic<IDXGISwapChain*> g_primarySwapChain{nullptr};

bool g_autoInitTried = false;
bool g_prevToggleKeyDown = false;
bool g_prevModeKeyDown = false;
bool g_prevRecenterKeyDown = false;
bool g_prev6DoFKeyDown = false;
bool g_prevIpdDecDown = false;
bool g_prevIpdIncDown = false;
bool g_prevCtrlUpDown = false;
bool g_prevCtrlDownDown = false;
bool g_prevCtrlLeftDown = false;
bool g_prevCtrlRightDown = false;
bool g_prevF5Down = false;
bool g_prevF10Down = false;
bool g_prevF11Down = false;
bool g_prevBracketLDown = false;
bool g_prevBracketRDown = false;
bool g_prevMinusDown = false;
bool g_prevEqualsDown = false;
std::atomic<uint64_t> g_presentCount{0};

bool IsCtrlDown() {
    return ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
           ((GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0) ||
           ((GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0);
}
std::atomic<uint64_t> g_resizeCount{0};

HANDLE g_unloadEvent = nullptr;
HANDLE g_unloadDoneEvent = nullptr;

struct ScopedHookCounter {
    ScopedHookCounter() { g_inHookCount.fetch_add(1, std::memory_order_acq_rel); }
    ~ScopedHookCounter() { g_inHookCount.fetch_sub(1, std::memory_order_acq_rel); }
};

struct VisibleWindowSearch {
    DWORD pid = 0;
    HWND found = nullptr;
};

BOOL CALLBACK EnumVisibleWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<VisibleWindowSearch*>(lParam);
    DWORD winPid = 0;
    GetWindowThreadProcessId(hwnd, &winPid);
    if (winPid != ctx->pid) {
        return TRUE;
    }
    if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) {
        return TRUE;
    }
    if ((rc.right - rc.left) >= 320 && (rc.bottom - rc.top) >= 240) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

bool FindVisibleProcessWindow() {
    VisibleWindowSearch search{};
    search.pid = GetCurrentProcessId();
    EnumWindows(EnumVisibleWindowProc, reinterpret_cast<LPARAM>(&search));
    return search.found != nullptr;
}

bool ResolveSwapChainVTable(void** outPresent, void** outResizeBuffers) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"BF1VR_DummyDX11Wnd";
    RegisterClassExW(&wc);

    HWND dummyHwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"",
        WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!dummyHwnd) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 64;
    sd.BufferDesc.Height = 64;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = dummyHwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* dummySwapChain = nullptr;
    ID3D11Device* dummyDevice = nullptr;
    ID3D11DeviceContext* dummyContext = nullptr;
    D3D_FEATURE_LEVEL featureLevel{};

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        nullptr,
        0,
        D3D11_SDK_VERSION,
        &sd,
        &dummySwapChain,
        &dummyDevice,
        &featureLevel,
        &dummyContext);

    if (FAILED(hr) || !dummySwapChain) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            0,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &sd,
            &dummySwapChain,
            &dummyDevice,
            &featureLevel,
            &dummyContext);
    }

    bool ok = false;
    if (SUCCEEDED(hr) && dummySwapChain) {
        void** vtable = *reinterpret_cast<void***>(dummySwapChain);
        *outPresent = vtable[8];
        *outResizeBuffers = vtable[13];
        ok = (*outPresent != nullptr && *outResizeBuffers != nullptr);
    }

    if (dummySwapChain) dummySwapChain->Release();
    if (dummyContext) dummyContext->Release();
    if (dummyDevice) dummyDevice->Release();
    DestroyWindow(dummyHwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return ok;
}

void ClearSwapChainBackBufferForBlackout(IDXGISwapChain* pSwapChain) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> bb;
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    if (FAILED(pSwapChain->GetBuffer(0, IID_PPV_ARGS(&bb))) || !bb ||
        FAILED(pSwapChain->GetDevice(IID_PPV_ARGS(&dev))) || !dev) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    dev->GetImmediateContext(&ctx);
    if (!ctx) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    if (SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)) && rtv) {
        const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        ctx->ClearRenderTargetView(rtv.Get(), black);
    }
}

void TryInitOpenXRFromSwapChain(IDXGISwapChain* pSwapChain) {
    Microsoft::WRL::ComPtr<ID3D11Device> dev;
    if (SUCCEEDED(pSwapChain->GetDevice(IID_PPV_ARGS(&dev))) && dev) {
        OpenXRBridge::Instance().TryInitAsync(dev.Get(), g_cfg);
    }
}

HRESULT STDMETHODCALLTYPE HookedPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    ScopedHookCounter guard;

    if (g_unloading.load(std::memory_order_acquire)) {
        return g_origPresent(pSwapChain, SyncInterval, Flags);
    }

    if ((Flags & DXGI_PRESENT_TEST) != 0) {
        HRESULT testHr = g_origPresent(pSwapChain, SyncInterval, Flags);
        if (testHr == DXGI_STATUS_OCCLUDED &&
            g_vrEnabled.load(std::memory_order_acquire) &&
            OpenXRBridge::Instance().IsInitialized()) {
            return S_OK;
        }
        return testHr;
    }

    const uint64_t presentIdx = g_presentCount.load(std::memory_order_relaxed) + 1;

    DXGI_SWAP_CHAIN_DESC desc{};
    bool gotDesc = SUCCEEDED(pSwapChain->GetDesc(&desc));
    IDXGISwapChain* primary = g_primarySwapChain.load(std::memory_order_acquire);
    bool isPrimarySwapChain = (primary != nullptr)
        ? (pSwapChain == primary)
        : (gotDesc && desc.BufferDesc.Width >= 320 && desc.BufferDesc.Height >= 240);
    if (isPrimarySwapChain && primary == nullptr) {
        g_primarySwapChain.store(pSwapChain, std::memory_order_release);
    }

    if (isPrimarySwapChain && !g_firstPresentLogged.exchange(true, std::memory_order_acq_rel)) {
        LOG_INFO("First HookedPresent: SwapChain %ux%u fmt=%d buffers=%u effect=%d windowed=%d hwnd=%p",
                 desc.BufferDesc.Width,
                 desc.BufferDesc.Height,
                 static_cast<int>(desc.BufferDesc.Format),
                 desc.BufferCount,
                 static_cast<int>(desc.SwapEffect),
                 desc.Windowed ? 1 : 0,
                 desc.OutputWindow);
    }

    if (isPrimarySwapChain && g_cfg.keepWindowFocus && desc.OutputWindow && !WindowFocus::Instance().IsAttached()) {
        WindowFocus::Instance().Attach(desc.OutputWindow);
    }

    // Edge-triggered hotkey polling (avoids WndProc / SetWindowsHookEx conflicts)
    const bool ctrlDown = IsCtrlDown();

    bool toggleDown = (GetAsyncKeyState(g_cfg.toggleVRKey) & 0x8000) != 0;
    if (toggleDown && !g_prevToggleKeyDown) {
        if (ctrlDown) {
            LOG_INFO("Safe unload hotkey triggered on render thread; shutting down OpenXR");
            g_unloading.store(true, std::memory_order_release);
            g_vrEnabled.store(false, std::memory_order_release);
            CameraHook::Instance().SetStereoActive(false);
            InfantryControls::Instance().ReleaseAll();
            OpenXRBridge::Instance().Shutdown();
            g_vrCleanedUp.store(true, std::memory_order_release);
            if (g_unloadEvent) {
                SetEvent(g_unloadEvent);
            }
            g_prevToggleKeyDown = true;
            return g_origPresent(pSwapChain, SyncInterval, Flags);
        }

        bool nowEnabled = !g_vrEnabled.load(std::memory_order_acquire);
        g_vrEnabled.store(nowEnabled, std::memory_order_release);
        if (!nowEnabled) {
            InfantryControls::Instance().ReleaseAll();
        }
        LOG_INFO("Hotkey ToggleVR -> %s", nowEnabled ? "ON" : "OFF");
        if (nowEnabled && !OpenXRBridge::Instance().IsInitialized() && isPrimarySwapChain) {
            TryInitOpenXRFromSwapChain(pSwapChain);
        }
    }
    g_prevToggleKeyDown = toggleDown;

    bool f5Down = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
    if (f5Down && !g_prevF5Down) {
        OpenXRBridge::Instance().TogglePanel();
    }
    g_prevF5Down = f5Down;

    bool modeDown = (GetAsyncKeyState(g_cfg.toggleModeKey) & 0x8000) != 0;
    if (modeDown && !g_prevModeKeyDown) {
        OpenXRBridge::Instance().ToggleMode();
        OpenXRBridge::Instance().NotifyManualModeSwitch();
    }
    g_prevModeKeyDown = modeDown;

    bool recenterDown = (GetAsyncKeyState(g_cfg.recenterKey) & 0x8000) != 0;
    if (recenterDown && !g_prevRecenterKeyDown) {
        if (ctrlDown) {
            SaveLiveConfig();
        } else {
            OpenXRBridge::Instance().Recenter(g_cfg.theaterDistance);
        }
    }
    g_prevRecenterKeyDown = recenterDown;

    bool dofDown = (GetAsyncKeyState(g_cfg.toggle6DoFKey) & 0x8000) != 0;
    if (dofDown && !g_prev6DoFKeyDown) {
        SetLive6DoF(!g_cfg.enable6DoFTranslation);
    }
    g_prev6DoFKeyDown = dofDown;

    bool f10Down = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    if (f10Down && !g_prevF10Down) {
        SaveLiveConfig();
    }
    g_prevF10Down = f10Down;

    bool f11Down = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (f11Down && !g_prevF11Down) {
        SetLiveDesktopCloak(!GetLiveDesktopCloak());
    }
    g_prevF11Down = f11Down;

    bool ipdDecDown = (GetAsyncKeyState(g_cfg.ipdDecKey) & 0x8000) != 0;
    bool minusDown = !ctrlDown && ((GetAsyncKeyState(VK_OEM_MINUS) & 0x8000) != 0);
    bool ctrlDownDown = ctrlDown && ((GetAsyncKeyState(VK_DOWN) & 0x8000) != 0);
    if ((ipdDecDown && !g_prevIpdDecDown) || (minusDown && !g_prevMinusDown) || (ctrlDownDown && !g_prevCtrlDownDown)) {
        SetLiveIpdMeters(g_cfg.ipd - 0.002f);
    }
    g_prevIpdDecDown = ipdDecDown;
    g_prevMinusDown = minusDown;
    g_prevCtrlDownDown = ctrlDownDown;

    bool ipdIncDown = (GetAsyncKeyState(g_cfg.ipdIncKey) & 0x8000) != 0;
    bool equalsDown = !ctrlDown && ((GetAsyncKeyState(VK_OEM_PLUS) & 0x8000) != 0);
    bool ctrlUpDown = ctrlDown && ((GetAsyncKeyState(VK_UP) & 0x8000) != 0);
    if ((ipdIncDown && !g_prevIpdIncDown) || (equalsDown && !g_prevEqualsDown) || (ctrlUpDown && !g_prevCtrlUpDown)) {
        SetLiveIpdMeters(g_cfg.ipd + 0.002f);
    }
    g_prevIpdIncDown = ipdIncDown;
    g_prevEqualsDown = equalsDown;
    g_prevCtrlUpDown = ctrlUpDown;

    bool bracketLDown = !ctrlDown && ((GetAsyncKeyState(VK_OEM_4) & 0x8000) != 0);
    bool ctrlLeftDown = ctrlDown && ((GetAsyncKeyState(VK_LEFT) & 0x8000) != 0);
    if ((bracketLDown && !g_prevBracketLDown) || (ctrlLeftDown && !g_prevCtrlLeftDown)) {
        SetLiveStereoFovDeg(g_cfg.stereoFovDeg - 4.0f);
    }
    g_prevBracketLDown = bracketLDown;
    g_prevCtrlLeftDown = ctrlLeftDown;

    bool bracketRDown = !ctrlDown && ((GetAsyncKeyState(VK_OEM_6) & 0x8000) != 0);
    bool ctrlRightDown = ctrlDown && ((GetAsyncKeyState(VK_RIGHT) & 0x8000) != 0);
    if ((bracketRDown && !g_prevBracketRDown) || (ctrlRightDown && !g_prevCtrlRightDown)) {
        SetLiveStereoFovDeg(g_cfg.stereoFovDeg + 4.0f);
    }
    g_prevBracketRDown = bracketRDown;
    g_prevCtrlRightDown = ctrlRightDown;

    if (isPrimarySwapChain && !g_autoInitTried) {
        g_autoInitTried = true;
        if (g_cfg.autoInit) {
            g_vrEnabled.store(true, std::memory_order_release);
            TryInitOpenXRFromSwapChain(pSwapChain);
        }
    }

    bool vrOn = g_vrEnabled.load(std::memory_order_acquire) &&
                OpenXRBridge::Instance().IsInitialized() &&
                OpenXRBridge::Instance().IsSessionRunning() &&
                OpenXRBridge::Instance().GetMode() == VRMode::Projection;
    CameraHook::Instance().SetStereoActive(vrOn && !g_unloading.load(std::memory_order_acquire));

    if (isPrimarySwapChain && g_cfg.interceptExclusiveFullscreen) {
        static std::atomic<bool> s_checkedInitialFs{false};
        if (!s_checkedInitialFs.exchange(true, std::memory_order_acq_rel)) {
            // 启动首帧：若仍处于独占全屏则直接通过原始接口退出，并默认切换为无边框全屏提升性能
            SwapChainSizeHook::Instance().EnsureBorderlessAndExitExclusive(
                pSwapChain, gotDesc ? desc.OutputWindow : nullptr);
        }
    }

    const bool isMinimized = isPrimarySwapChain && gotDesc && desc.OutputWindow &&
                             (((GetWindowLongW(desc.OutputWindow, GWL_STYLE) & WS_MINIMIZE) != 0) ||
                              (IsIconic(desc.OutputWindow) != FALSE));

    bool submitted = false;
    if (isPrimarySwapChain &&
        g_vrEnabled.load(std::memory_order_acquire) &&
        OpenXRBridge::Instance().IsInitialized()) {
        submitted = OpenXRBridge::Instance().OnPresent(isMinimized ? nullptr : pSwapChain, g_cfg);
        if (submitted && !isMinimized && g_cfg.hideDesktopInVR && OpenXRBridge::Instance().IsSessionRunning()) {
            ClearSwapChainBackBufferForBlackout(pSwapChain);
        }
    }
    g_presentCount.fetch_add(1, std::memory_order_relaxed);

    HRESULT hr = S_OK;
    if (!isMinimized) {
        const bool forceSync0 = g_cfg.forceDesktopSyncInterval0 && OpenXRBridge::Instance().IsInitialized();
        UINT effectiveSync = forceSync0 ? 0 : SyncInterval;
        hr = g_origPresent(pSwapChain, effectiveSync, Flags);
        if (hr == DXGI_STATUS_OCCLUDED &&
            isPrimarySwapChain &&
            g_vrEnabled.load(std::memory_order_acquire) &&
            OpenXRBridge::Instance().IsInitialized()) {
            static std::atomic<bool> s_loggedOccluded{false};
            if (!s_loggedOccluded.exchange(true, std::memory_order_acq_rel)) {
                LOG_INFO("HookedPresent: DXGI_STATUS_OCCLUDED -> returning S_OK to keep VR streaming");
            }
            hr = S_OK;
        }
    }

    if (isPrimarySwapChain &&
        g_cfg.enableCameraMonitor &&
        CameraMonitor::Instance().IsBuildSupported() &&
        (presentIdx % static_cast<uint64_t>(g_cfg.logCameraInterval) == 0)) {
        CameraSnapshot cam = CameraMonitor::Instance().ReadCameraSnapshot();
        LOG_INFO("Camera: %s", CameraMonitor::Instance().FormatSnapshot(cam).c_str());
    }

    return hr;
}

HRESULT STDMETHODCALLTYPE HookedResizeBuffers(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags) {
    ScopedHookCounter guard;

    if (g_unloading.load(std::memory_order_acquire)) {
        return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }

    uint64_t n = g_resizeCount.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 20 || (n % 60) == 0) {
        LOG_INFO("HookedResizeBuffers #%llu: %ux%u buffers=%u fmt=%d",
                 n, Width, Height, BufferCount, static_cast<int>(NewFormat));
    }

    DXGI_SWAP_CHAIN_DESC scDesc{};
    bool gotDesc = SUCCEEDED(pSwapChain->GetDesc(&scDesc));
    bool isMinimized = gotDesc && scDesc.OutputWindow &&
                       (((GetWindowLongW(scDesc.OutputWindow, GWL_STYLE) & WS_MINIMIZE) != 0) ||
                        (IsIconic(scDesc.OutputWindow) != FALSE));
    if (isMinimized || Width == 0 || Height == 0) {
        if (n <= 20 || (n % 60) == 0) {
            LOG_INFO("HookedResizeBuffers #%llu: %ux%u (minimized=%d) -> skipping OnBeforeResize",
                     n, Width, Height, isMinimized ? 1 : 0);
        }
        if (isMinimized && (Width == 0 || Height == 0)) {
            return S_OK;
        }
        return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }

    // 尺寸与像素格式均未变化时跳过 OpenXR 缓存重建，防止同分辨率无意义 Resize 引起掉帧或白屏
    const bool sameSizeAndFmt = gotDesc &&
                                Width == scDesc.BufferDesc.Width &&
                                Height == scDesc.BufferDesc.Height &&
                                (NewFormat == DXGI_FORMAT_UNKNOWN || NewFormat == scDesc.BufferDesc.Format);
    if (!sameSizeAndFmt) {
        OpenXRBridge::Instance().OnBeforeResize();
    }
    return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

} // namespace

uint64_t GetPresentCallCount() {
    return g_presentCount.load(std::memory_order_relaxed);
}

uint64_t GetResizeCallCount() {
    return g_resizeCount.load(std::memory_order_relaxed);
}

bool SetLiveIpdMeters(float ipdMeters, bool fromDevice) {
    if (fromDevice) {
        if (ipdMeters < 0.055f) ipdMeters = 0.055f;
        if (ipdMeters > 0.075f) ipdMeters = 0.075f;
    } else {
        g_cfg.useDeviceIpd = false;
        if (ipdMeters < 0.020f) ipdMeters = 0.020f;
        if (ipdMeters > 0.120f) ipdMeters = 0.120f;
    }
    g_cfg.ipd = ipdMeters;
    CameraHook::Instance().SetConfig(g_cfg);
    if (!fromDevice) {
        LOG_INFO("Stereo: IPD -> %.3f m (manual)", g_cfg.ipd);
    }
    return true;
}

void SetLiveUseDeviceIpd(bool useDevice) {
    g_cfg.useDeviceIpd = useDevice;
    LOG_INFO("Stereo: UseDeviceIPD -> %s", useDevice ? "ON" : "OFF");
}

bool GetLiveUseDeviceIpd() {
    return g_cfg.useDeviceIpd;
}

void SetLiveStereoFovDeg(float deg) {
    if (deg < 60.0f) deg = 60.0f;
    if (deg > 180.0f) deg = 180.0f;
    g_cfg.stereoFovDeg = deg;
    CameraHook::Instance().SetConfig(g_cfg);
    LOG_INFO("Stereo: StereoFovDeg -> %.1f deg", g_cfg.stereoFovDeg);
}

float GetLiveStereoFovDeg() {
    return g_cfg.stereoFovDeg;
}

void SetLive6DoF(bool enable6DoF) {
    g_cfg.enable6DoFTranslation = enable6DoF;
    CameraHook::Instance().SetConfig(g_cfg);
    LOG_INFO("Stereo: 6DoF Translation -> %s", enable6DoF ? "ON (6DoF)" : "OFF (3DoF)");
}

float GetLiveIpdMeters() {
    return g_cfg.ipd;
}

bool GetLive6DoF() {
    return g_cfg.enable6DoFTranslation;
}

bool GetLiveOverrideFov() {
    return g_cfg.overrideFOV;
}

bool SaveLiveConfig() {
    bool ok = SaveStereoConfig(g_cfg);
    LOG_INFO("Config: SaveStereoConfig -> %s (ipd=%.3f, dof=%d, fovScale=%.2f)",
             ok ? "OK" : "FAILED",
             g_cfg.ipd,
             g_cfg.enable6DoFTranslation ? 6 : 3,
             g_cfg.projectionFovScale);
    return ok;
}

void SetLiveFovScale(float scale) {
    if (scale < 0.60f) scale = 0.60f;
    if (scale > 1.00f) scale = 1.00f;
    g_cfg.projectionFovScale = scale;
    CameraHook::Instance().SetConfig(g_cfg);
    LOG_INFO("Stereo: ProjectionFovScale -> %.2f", g_cfg.projectionFovScale);
}

float GetLiveFovScale() {
    return g_cfg.projectionFovScale;
}

void SetLiveProjectionFovScale(float scale) {
    SetLiveFovScale(scale);
}

float GetLiveProjectionFovScale() {
    return GetLiveFovScale();
}

void SetLivePoseQueueDepth(int depth) {
    if (depth < 1) depth = 1;
    if (depth > 4) depth = 4;
    g_cfg.poseQueueMaxDepth = depth;
    LOG_INFO("Stereo: PoseQueueMaxDepth -> %d", g_cfg.poseQueueMaxDepth);
}

int GetLivePoseQueueDepth() {
    return g_cfg.poseQueueMaxDepth;
}

void SetLiveSnapTurn(bool snap) {
    g_cfg.snapTurn = snap;
    LOG_INFO("Controls: SnapTurn -> %s", snap ? "ON" : "OFF");
}

bool GetLiveSnapTurn() {
    return g_cfg.snapTurn;
}

void SetLiveTurnSpeed(float speed) {
    if (speed < 50.0f) speed = 50.0f;
    if (speed > 5000.0f) speed = 5000.0f;
    g_cfg.smoothTurnSpeed = speed;
    LOG_INFO("Controls: SmoothTurnSpeed -> %.1f", g_cfg.smoothTurnSpeed);
}

float GetLiveTurnSpeed() {
    return g_cfg.smoothTurnSpeed;
}

bool GetLiveInfantryControls() {
    return g_cfg.enableInfantryControls;
}

void SetLiveHeadAim(bool enable) {
    g_cfg.enableHeadAim = enable;
    CameraHook::Instance().SetConfig(g_cfg);
    LOG_INFO("Controls: EnableHeadAim -> %s", enable ? "ON" : "OFF");
}

bool GetLiveHeadAim() {
    return g_cfg.enableHeadAim;
}

void SetLiveSnapTurnAngle(float deg) {
    if (deg < 10.0f) deg = 10.0f;
    if (deg > 90.0f) deg = 90.0f;
    g_cfg.snapTurnAngleDeg = deg;
    LOG_INFO("Controls: SnapTurnAngleDeg -> %.1f", g_cfg.snapTurnAngleDeg);
}

float GetLiveSnapTurnAngle() {
    return g_cfg.snapTurnAngleDeg;
}

void SetLiveSmoothTurnDeg(float degPerSec) {
    if (degPerSec < 15.0f) degPerSec = 15.0f;
    if (degPerSec > 360.0f) degPerSec = 360.0f;
    g_cfg.smoothTurnDegPerSec = degPerSec;
    LOG_INFO("Controls: SmoothTurnDegPerSec -> %.1f", g_cfg.smoothTurnDegPerSec);
}

float GetLiveSmoothTurnDeg() {
    return g_cfg.smoothTurnDegPerSec;
}

void SetLiveDesktopCloak(bool cloak) {
    g_cfg.hideDesktopInVR = cloak;
    LOG_INFO("Performance: DesktopBlackout -> %s", cloak ? "ON" : "OFF");
}

bool GetLiveDesktopCloak() {
    return g_cfg.hideDesktopInVR;
}

void SetLiveAutoSwitchDeploy(bool enable) {
    g_cfg.autoSwitchDeployMode = enable;
    LOG_INFO("VR: AutoSwitchDeployMode -> %s", enable ? "ON" : "OFF");
}

bool GetLiveAutoSwitchDeploy() {
    return g_cfg.autoSwitchDeployMode;
}

bool GetLiveDisableTaa() {
    return g_cfg.disableTaa;
}

void SetLiveDisableTaa(bool enabled) {
    g_cfg.disableTaa = enabled;
    bf1vr::SetTaaDisabled(enabled);
    LOG_INFO("Stereo: DisableTAA -> %s", enabled ? "ON" : "OFF");
}

float GetLiveHudSafeArea() {
    return g_cfg.hudSafeArea;
}

void SetLiveHudSafeArea(float safeArea) {
    if (safeArea < 0.50f) safeArea = 0.50f;
    if (safeArea > 1.00f) safeArea = 1.00f;
    g_cfg.hudSafeArea = safeArea;
    bf1vr::SetHudSafeArea(safeArea, safeArea);
    LOG_INFO("Stereo: HudSafeArea -> %.2f", g_cfg.hudSafeArea);
}

float GetLiveTheaterDistance() {
    return g_cfg.theaterDistance;
}

void SetLiveTheaterDistance(float distMeters) {
    if (distMeters < 0.80f) distMeters = 0.80f;
    if (distMeters > 3.50f) distMeters = 3.50f;
    g_cfg.theaterDistance = distMeters;
    LOG_INFO("VR: TheaterDistance -> %.2fm", g_cfg.theaterDistance);
}

bool GetLiveAfrStereo() {
    return g_cfg.afrStereo;
}

void SetLiveAfrStereo(bool enabled) {
    g_cfg.afrStereo = enabled;
    CameraHook::Instance().SetConfig(g_cfg);
    LOG_INFO("Stereo: AfrStereo -> %s", enabled ? "ON (AFR)" : "OFF (Mono Sync)");
}

void RunDelayedInitAndControlLoop() {
    g_cfg = LoadConfig();
    if (!IsCurrentProcessTargeted(g_cfg)) {
        // Non-targeted process: exit silently with zero log file, zero pipe, and zero hooks.
        return;
    }

    Logger::Instance().Init(g_cfg.logLevel);
    LOG_INFO("BF1VR Phase 1.5 DXGI Proxy initialized (PID=%lu)", GetCurrentProcessId());

    g_unloadEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_unloadDoneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    while (!g_unloading.load(std::memory_order_acquire)) {
        if (GetModuleHandleW(L"d3d11.dll") != nullptr && FindVisibleProcessWindow()) {
            break;
        }
        Sleep(50);
    }

    if (g_unloading.load(std::memory_order_acquire)) {
        if (g_unloadDoneEvent) SetEvent(g_unloadDoneEvent);
        Logger::Instance().Shutdown();
        return;
    }

    LOG_INFO("d3d11.dll and visible window detected at +%.2f ms", Logger::Instance().ElapsedMs());

    if (!ResolveSwapChainVTable(&g_presentTarget, &g_resizeBuffersTarget)) {
        LOG_ERR("Failed to resolve IDXGISwapChain vtable via dummy device");
        if (g_unloadDoneEvent) SetEvent(g_unloadDoneEvent);
        Logger::Instance().Shutdown();
        return;
    }

    if (MH_Initialize() != MH_OK) {
        LOG_ERR("MH_Initialize failed");
        if (g_unloadDoneEvent) SetEvent(g_unloadDoneEvent);
        Logger::Instance().Shutdown();
        return;
    }

    if (MH_CreateHook(g_presentTarget, reinterpret_cast<void*>(&HookedPresent), reinterpret_cast<void**>(&g_origPresent)) != MH_OK ||
        MH_CreateHook(g_resizeBuffersTarget, reinterpret_cast<void*>(&HookedResizeBuffers), reinterpret_cast<void**>(&g_origResizeBuffers)) != MH_OK ||
        MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        LOG_ERR("Failed to create or enable MinHook hooks");
        MH_Uninitialize();
        if (g_unloadDoneEvent) SetEvent(g_unloadDoneEvent);
        Logger::Instance().Shutdown();
        return;
    }

    g_hooksInstalled.store(true, std::memory_order_release);
    LOG_INFO("MinHook installed (Present=%p, ResizeBuffers=%p) at +%.2f ms",
             g_presentTarget, g_resizeBuffersTarget, Logger::Instance().ElapsedMs());

    if (g_cfg.enableCameraMonitor) {
        CameraMonitor::Instance().InitBuildGuard();
    }
    CameraHook::Instance().InitAndInstall(g_cfg);
    WeaponVrHook::Instance().InitAndInstall(g_cfg);
    SkeletonIkHook::Instance().InitAndInstall(g_cfg);
    bf1vr::SetTaaDisabled(g_cfg.disableTaa);
    bf1vr::SetHudSafeArea(g_cfg.hudSafeArea, g_cfg.hudSafeArea);
    SwapChainSizeHook::Instance().InitAndInstall(g_cfg);

    ControlPipe::Instance().Start(g_cfg);

    if (g_unloadEvent) {
        WaitForSingleObject(g_unloadEvent, INFINITE);
    }

    ControlPipe::Instance().Stop();
    WindowFocus::Instance().Detach();
    InfantryControls::Instance().ReleaseAll();
    SkeletonIkHook::Instance().Shutdown();
    WeaponVrHook::Instance().Shutdown();
    CameraHook::Instance().Shutdown();
    SwapChainSizeHook::Instance().Shutdown();

    while (g_inHookCount.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }

    if (!g_vrCleanedUp.exchange(true, std::memory_order_acq_rel)) {
        OpenXRBridge::Instance().Shutdown();
    }

    MH_DisableHook(MH_ALL_HOOKS);
    if (g_presentTarget) MH_RemoveHook(g_presentTarget);
    if (g_resizeBuffersTarget) MH_RemoveHook(g_resizeBuffersTarget);
    MH_Uninitialize();
    g_hooksInstalled.store(false, std::memory_order_release);

    LOG_INFO("Safe unload complete (Present calls=%llu, ResizeBuffers calls=%llu); DXGI forwarder remains active",
             g_presentCount.load(std::memory_order_relaxed),
             g_resizeCount.load(std::memory_order_relaxed));
    Logger::Instance().Shutdown();

    if (g_unloadDoneEvent) {
        SetEvent(g_unloadDoneEvent);
    }
}

void RequestSafeUnloadAndWait() {
    g_unloading.store(true, std::memory_order_release);
    g_vrEnabled.store(false, std::memory_order_release);
    if (g_unloadEvent) {
        SetEvent(g_unloadEvent);
    }
    if (g_unloadDoneEvent) {
        WaitForSingleObject(g_unloadDoneEvent, 2000);
    }
}

} // namespace bf1vr
