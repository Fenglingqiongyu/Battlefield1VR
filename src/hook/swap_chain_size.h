#pragma once

#include "core/config.h"

#include <Windows.h>

struct IDXGISwapChain;

namespace bf1vr {

class SwapChainSizeHook {
public:
    static SwapChainSizeHook& Instance();

    bool InitAndInstall(const Config& cfg);
    void Shutdown();

    bool IsActive() const;
    int GetVirtualSize() const;

    /// 将游戏窗口切换为无边框全屏（WS_POPUP 铺满当前显示器），避免全屏/窗口化性能下降
    void EnsureBorderlessWindow(HWND hwnd);

    /// 启动首帧检查：若当前真实处于独占全屏则通过原始接口退出，并强制转为无边框全屏
    void EnsureBorderlessAndExitExclusive(IDXGISwapChain* pSwapChain, HWND hwnd);

private:
    SwapChainSizeHook() = default;
    ~SwapChainSizeHook() = default;
    SwapChainSizeHook(const SwapChainSizeHook&) = delete;
    SwapChainSizeHook& operator=(const SwapChainSizeHook&) = delete;
};

} // namespace bf1vr
