#include "hook/swap_chain_size.h"
#include "core/logger.h"

#include <MinHook.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <Windows.h>
#include <atomic>

namespace bf1vr {

namespace {

using GetDisplayModeListFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIOutput*, DXGI_FORMAT, UINT, UINT*, DXGI_MODE_DESC*);
using FindClosestMatchingModeFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIOutput*, const DXGI_MODE_DESC*, DXGI_MODE_DESC*, IUnknown*);
using SetFullscreenStateFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain*, BOOL, IDXGIOutput*);
using GetFullscreenStateFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain*, BOOL*, IDXGIOutput**);

GetDisplayModeListFn g_origGetDisplayModeList = nullptr;
FindClosestMatchingModeFn g_origFindClosestMatchingMode = nullptr;
SetFullscreenStateFn g_origSetFullscreenState = nullptr;
GetFullscreenStateFn g_origGetFullscreenState = nullptr;

void* g_getDisplayModeListTarget = nullptr;
void* g_findClosestMatchingModeTarget = nullptr;
void* g_setFullscreenStateTarget = nullptr;
void* g_getFullscreenStateTarget = nullptr;

std::atomic<int> g_virtualSize{0};
std::atomic<bool> g_interceptFullscreen{false};
std::atomic<bool> g_spoofedFullscreen{false};
std::atomic<bool> g_loggedFsIntercept{false};
std::atomic<bool> g_loggedBorderless{false};
std::atomic<bool> g_hooksInstalled{false};
std::atomic<bool> g_shuttingDown{false};
std::atomic<int32_t> g_inHookCount{0};

// 将游戏窗口切换为无边框全屏（WS_POPUP 覆盖所在显示器），兼顾高性能与 VR 兼容
void ApplyBorderlessFullscreenStyle(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & WS_MINIMIZE) != 0 || IsIconic(hwnd) != FALSE) {
        return;
    }

    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }

    const int monX = mi.rcMonitor.left;
    const int monY = mi.rcMonitor.top;
    const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
    const int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    if (monW <= 0 || monH <= 0) {
        return;
    }

    RECT curRect{};
    GetWindowRect(hwnd, &curRect);
    constexpr LONG_PTR kBorderMask =
        WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_DLGFRAME | WS_BORDER;
    const bool alreadyBorderless =
        ((style & WS_POPUP) != 0) &&
        ((style & kBorderMask) == 0) &&
        curRect.left == monX && curRect.top == monY &&
        (curRect.right - curRect.left) == monW &&
        (curRect.bottom - curRect.top) == monH;
    if (alreadyBorderless) {
        return;
    }

    const LONG_PTR newStyle = (style & ~kBorderMask) | WS_POPUP | WS_VISIBLE;
    SetWindowLongPtrW(hwnd, GWL_STYLE, newStyle);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle & ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE));
    SetWindowPos(
        hwnd,
        nullptr,
        monX,
        monY,
        monW,
        monH,
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    if (!g_loggedBorderless.exchange(true, std::memory_order_acq_rel)) {
        LOG_INFO("SwapChainSize: switched game window %p to borderless fullscreen (%dx%d at %d,%d)",
                 hwnd, monW, monH, monX, monY);
    }
}

struct ScopedSizeHookCounter {
    ScopedSizeHookCounter() { g_inHookCount.fetch_add(1, std::memory_order_acq_rel); }
    ~ScopedSizeHookCounter() { g_inHookCount.fetch_sub(1, std::memory_order_acq_rel); }
};

HRESULT STDMETHODCALLTYPE HookedGetDisplayModeList(
    IDXGIOutput* pOutput,
    DXGI_FORMAT EnumFormat,
    UINT Flags,
    UINT* pNumModes,
    DXGI_MODE_DESC* pDesc) {
    ScopedSizeHookCounter guard;
    return g_origGetDisplayModeList(pOutput, EnumFormat, Flags, pNumModes, pDesc);
}

HRESULT STDMETHODCALLTYPE HookedFindClosestMatchingMode(
    IDXGIOutput* pOutput,
    const DXGI_MODE_DESC* pModeToMatch,
    DXGI_MODE_DESC* pClosestMatch,
    IUnknown* pConcernedDevice) {
    ScopedSizeHookCounter guard;
    return g_origFindClosestMatchingMode(pOutput, pModeToMatch, pClosestMatch, pConcernedDevice);
}

HRESULT STDMETHODCALLTYPE HookedSetFullscreenState(
    IDXGISwapChain* pSwapChain,
    BOOL Fullscreen,
    IDXGIOutput* pTarget) {
    ScopedSizeHookCounter guard;

    if (!g_shuttingDown.load(std::memory_order_acquire) &&
        g_interceptFullscreen.load(std::memory_order_acquire)) {
        if (Fullscreen == TRUE) {
            // 若当前真实处于独占全屏，先用原始接口退回窗口态；否则不重复调用 SetFullscreenState(FALSE)
            if (g_origGetFullscreenState) {
                BOOL realFs = FALSE;
                if (SUCCEEDED(g_origGetFullscreenState(pSwapChain, &realFs, nullptr)) && realFs == TRUE) {
                    g_origSetFullscreenState(pSwapChain, FALSE, nullptr);
                }
            }
            DXGI_SWAP_CHAIN_DESC desc{};
            if (pSwapChain && SUCCEEDED(pSwapChain->GetDesc(&desc)) && desc.OutputWindow) {
                ApplyBorderlessFullscreenStyle(desc.OutputWindow);
            }
            // 置位伪装标志并直接返回 S_OK，配合 GetFullscreenState 彻底打断 BF1 每帧重试 ResizeBuffers 死循环
            g_spoofedFullscreen.store(true, std::memory_order_release);
            if (!g_loggedFsIntercept.exchange(true, std::memory_order_acq_rel)) {
                LOG_INFO("SwapChainSize: intercepted SetFullscreenState(TRUE) -> borderless fullscreen + spoofed TRUE");
            }
            return S_OK;
        }
        g_spoofedFullscreen.store(false, std::memory_order_release);
    }

    return g_origSetFullscreenState(pSwapChain, Fullscreen, pTarget);
}

HRESULT STDMETHODCALLTYPE HookedGetFullscreenState(
    IDXGISwapChain* pSwapChain,
    BOOL* pFullscreen,
    IDXGIOutput** ppTarget) {
    ScopedSizeHookCounter guard;

    HRESULT hr = g_origGetFullscreenState(pSwapChain, pFullscreen, ppTarget);
    if (!g_shuttingDown.load(std::memory_order_acquire) &&
        g_interceptFullscreen.load(std::memory_order_acquire) &&
        g_spoofedFullscreen.load(std::memory_order_acquire) &&
        SUCCEEDED(hr)) {
        // 对游戏引擎回报“已处于全屏”，防止 BF1 认为切换失败而每帧疯狂重建 SwapChain
        if (pFullscreen) {
            *pFullscreen = TRUE;
        }
        if (ppTarget && *ppTarget == nullptr && pSwapChain) {
            pSwapChain->GetContainingOutput(ppTarget);
        }
        return S_OK;
    }
    return hr;
}

} // namespace

SwapChainSizeHook& SwapChainSizeHook::Instance() {
    static SwapChainSizeHook* instance = new SwapChainSizeHook();
    return *instance;
}

bool SwapChainSizeHook::IsActive() const {
    return g_hooksInstalled.load(std::memory_order_acquire) &&
           g_interceptFullscreen.load(std::memory_order_acquire);
}

int SwapChainSizeHook::GetVirtualSize() const {
    return g_virtualSize.load(std::memory_order_acquire);
}

void SwapChainSizeHook::EnsureBorderlessWindow(HWND hwnd) {
    ApplyBorderlessFullscreenStyle(hwnd);
}

void SwapChainSizeHook::EnsureBorderlessAndExitExclusive(IDXGISwapChain* pSwapChain, HWND hwnd) {
    if (pSwapChain && g_origGetFullscreenState && g_origSetFullscreenState) {
        BOOL realFs = FALSE;
        if (SUCCEEDED(g_origGetFullscreenState(pSwapChain, &realFs, nullptr)) && realFs == TRUE) {
            HRESULT fsHr = g_origSetFullscreenState(pSwapChain, FALSE, nullptr);
            g_spoofedFullscreen.store(true, std::memory_order_release);
            LOG_INFO("SwapChainSize: exited initial exclusive fullscreen directly (hr=0x%08lX)", fsHr);
        }
    }
    if (hwnd) {
        ApplyBorderlessFullscreenStyle(hwnd);
    }
}

bool SwapChainSizeHook::InitAndInstall(const Config& cfg) {
    g_virtualSize.store(cfg.virtualRenderSize, std::memory_order_release);
    g_interceptFullscreen.store(cfg.interceptExclusiveFullscreen, std::memory_order_release);

    if (!cfg.interceptExclusiveFullscreen) {
        LOG_INFO("SwapChainSize: InterceptExclusiveFullscreen=0; disabled");
        return false;
    }
    if (g_hooksInstalled.load(std::memory_order_acquire)) {
        return true;
    }

    Microsoft::WRL::ComPtr<IDXGIFactory> factory;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void**>(factory.GetAddressOf()))) ||
        !factory) {
        LOG_WARN("SwapChainSize: CreateDXGIFactory failed; skipping");
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED(factory->EnumAdapters(0, &adapter)) && adapter) {
        Microsoft::WRL::ComPtr<IDXGIOutput> output;
        if (SUCCEEDED(adapter->EnumOutputs(0, &output)) && output) {
            void** outVtable = *reinterpret_cast<void***>(output.Get());
            g_getDisplayModeListTarget = outVtable[8];
            g_findClosestMatchingModeTarget = outVtable[9];
        } else {
            LOG_INFO("SwapChainSize: EnumOutputs(0) unavailable (headless/WARP); skipping IDXGIOutput hooks");
        }
    }

    if (cfg.interceptExclusiveFullscreen) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"BF1VR_DummySizeWnd";
        RegisterClassExW(&wc);

        HWND hwnd = CreateWindowExW(
            0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
            0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
        if (hwnd) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 1;
            sd.BufferDesc.Width = 64;
            sd.BufferDesc.Height = 64;
            sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = hwnd;
            sd.SampleDesc.Count = 1;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

            Microsoft::WRL::ComPtr<IDXGISwapChain> sc;
            Microsoft::WRL::ComPtr<ID3D11Device> dev;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
            D3D_FEATURE_LEVEL fl{};
            HRESULT hr = D3D11CreateDeviceAndSwapChain(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                &sd, sc.GetAddressOf(), dev.GetAddressOf(), &fl, ctx.GetAddressOf());
            if (FAILED(hr) || !sc) {
                hr = D3D11CreateDeviceAndSwapChain(
                    nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                    &sd, sc.GetAddressOf(), dev.GetAddressOf(), &fl, ctx.GetAddressOf());
            }
            if (SUCCEEDED(hr) && sc) {
                void** scVtable = *reinterpret_cast<void***>(sc.Get());
                g_setFullscreenStateTarget = scVtable[10];
                g_getFullscreenStateTarget = scVtable[11];
            }
            DestroyWindow(hwnd);
        }
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
    }

    bool anyInstalled = false;
    if (g_getDisplayModeListTarget && g_findClosestMatchingModeTarget) {
        if (MH_CreateHook(
                g_getDisplayModeListTarget,
                reinterpret_cast<void*>(&HookedGetDisplayModeList),
                reinterpret_cast<void**>(&g_origGetDisplayModeList)) == MH_OK &&
            MH_CreateHook(
                g_findClosestMatchingModeTarget,
                reinterpret_cast<void*>(&HookedFindClosestMatchingMode),
                reinterpret_cast<void**>(&g_origFindClosestMatchingMode)) == MH_OK) {
            MH_EnableHook(g_getDisplayModeListTarget);
            MH_EnableHook(g_findClosestMatchingModeTarget);
            anyInstalled = true;
        }
    }

    if (g_setFullscreenStateTarget) {
        if (MH_CreateHook(
                g_setFullscreenStateTarget,
                reinterpret_cast<void*>(&HookedSetFullscreenState),
                reinterpret_cast<void**>(&g_origSetFullscreenState)) == MH_OK) {
            MH_EnableHook(g_setFullscreenStateTarget);
            anyInstalled = true;
        }
    }

    if (g_getFullscreenStateTarget) {
        if (MH_CreateHook(
                g_getFullscreenStateTarget,
                reinterpret_cast<void*>(&HookedGetFullscreenState),
                reinterpret_cast<void**>(&g_origGetFullscreenState)) == MH_OK) {
            MH_EnableHook(g_getFullscreenStateTarget);
            anyInstalled = true;
        }
    }

    g_shuttingDown.store(false, std::memory_order_release);
    g_hooksInstalled.store(anyInstalled, std::memory_order_release);
    LOG_INFO("SwapChainSize: VirtualRenderSize=%dx%d | InterceptFullscreen=%d | hooks=%d",
             cfg.virtualRenderSize, cfg.virtualRenderSize,
             cfg.interceptExclusiveFullscreen ? 1 : 0,
             anyInstalled ? 1 : 0);
    return anyInstalled;
}

void SwapChainSizeHook::Shutdown() {
    g_shuttingDown.store(true, std::memory_order_release);

    if (g_getDisplayModeListTarget) MH_DisableHook(g_getDisplayModeListTarget);
    if (g_findClosestMatchingModeTarget) MH_DisableHook(g_findClosestMatchingModeTarget);
    if (g_setFullscreenStateTarget) MH_DisableHook(g_setFullscreenStateTarget);
    if (g_getFullscreenStateTarget) MH_DisableHook(g_getFullscreenStateTarget);

    while (g_inHookCount.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }

    if (g_getDisplayModeListTarget) {
        MH_RemoveHook(g_getDisplayModeListTarget);
        g_getDisplayModeListTarget = nullptr;
        g_origGetDisplayModeList = nullptr;
    }
    if (g_findClosestMatchingModeTarget) {
        MH_RemoveHook(g_findClosestMatchingModeTarget);
        g_findClosestMatchingModeTarget = nullptr;
        g_origFindClosestMatchingMode = nullptr;
    }
    if (g_setFullscreenStateTarget) {
        MH_RemoveHook(g_setFullscreenStateTarget);
        g_setFullscreenStateTarget = nullptr;
        g_origSetFullscreenState = nullptr;
    }
    if (g_getFullscreenStateTarget) {
        MH_RemoveHook(g_getFullscreenStateTarget);
        g_getFullscreenStateTarget = nullptr;
        g_origGetFullscreenState = nullptr;
    }
    g_spoofedFullscreen.store(false, std::memory_order_release);
    g_hooksInstalled.store(false, std::memory_order_release);
}

} // namespace bf1vr
