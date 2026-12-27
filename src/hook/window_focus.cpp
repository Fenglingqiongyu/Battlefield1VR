#include "hook/window_focus.h"
#include "core/logger.h"

#include <MinHook.h>
#include <imm.h>
#include <atomic>
#include <mutex>

namespace bf1vr {

namespace {

using ImmAssociateContextFn = HIMC(WINAPI*)(HWND, HIMC);
using ImmNotifyIMEFn = BOOL(WINAPI*)(HIMC, DWORD, DWORD, DWORD);
using IsIconicFn = BOOL(WINAPI*)(HWND);

std::mutex g_focusMutex;
HWND g_targetHwnd = nullptr;
std::atomic<HWND> g_atomicTargetHwnd{nullptr};
WNDPROC g_origWndProc = nullptr;
bool g_isUnicode = true;
std::atomic<bool> g_focusActive{false};
std::atomic<uint64_t> g_suppressedCount{0};

std::once_flag g_immLoadOnce;
ImmAssociateContextFn g_immAssociateContext = nullptr;
ImmNotifyIMEFn g_immNotifyIME = nullptr;
HIMC g_origImc = nullptr;
bool g_origImcSaved = false;

IsIconicFn g_origIsIconic = nullptr;
void* g_isIconicTarget = nullptr;
std::atomic<int32_t> g_inIsIconicCount{0};

BOOL WINAPI HookedIsIconic(HWND hwnd) {
    struct ScopedIsIconicCounter {
        ScopedIsIconicCounter() { g_inIsIconicCount.fetch_add(1, std::memory_order_acq_rel); }
        ~ScopedIsIconicCounter() { g_inIsIconicCount.fetch_sub(1, std::memory_order_acq_rel); }
    } guard;

    if (g_focusActive.load(std::memory_order_acquire) &&
        hwnd != nullptr &&
        hwnd == g_atomicTargetHwnd.load(std::memory_order_acquire)) {
        return FALSE;
    }
    return g_origIsIconic ? g_origIsIconic(hwnd) : FALSE;
}

void InstallIsIconicHook() {
    if (g_isIconicTarget) {
        return;
    }
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) {
        return;
    }
    void* target = reinterpret_cast<void*>(GetProcAddress(user32, "IsIconic"));
    if (!target) {
        return;
    }
    if (MH_CreateHook(
            target,
            reinterpret_cast<void*>(&HookedIsIconic),
            reinterpret_cast<void**>(&g_origIsIconic)) == MH_OK) {
        if (MH_EnableHook(target) == MH_OK) {
            g_isIconicTarget = target;
            LOG_INFO("WindowFocus: hooked user32!IsIconic");
        } else {
            MH_RemoveHook(target);
            g_origIsIconic = nullptr;
        }
    }
}

void RemoveIsIconicHook() {
    if (!g_isIconicTarget) {
        return;
    }
    MH_DisableHook(g_isIconicTarget);
    while (g_inIsIconicCount.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }
    MH_RemoveHook(g_isIconicTarget);
    g_isIconicTarget = nullptr;
    g_origIsIconic = nullptr;
}

void EnsureImmLoaded() {
    std::call_once(g_immLoadOnce, []() {
        HMODULE imm = GetModuleHandleW(L"imm32.dll");
        if (!imm) {
            imm = LoadLibraryW(L"imm32.dll");
        }
        if (imm) {
            g_immAssociateContext = reinterpret_cast<ImmAssociateContextFn>(
                GetProcAddress(imm, "ImmAssociateContext"));
            g_immNotifyIME = reinterpret_cast<ImmNotifyIMEFn>(
                GetProcAddress(imm, "ImmNotifyIME"));
        }
    });
}

void DisableImeForWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }
    EnsureImmLoaded();
    if (!g_immAssociateContext) {
        return;
    }
    HIMC prev = g_immAssociateContext(hwnd, nullptr);
    if (prev != nullptr) {
        if (g_immNotifyIME) {
            g_immNotifyIME(prev, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
        }
        if (!g_origImcSaved || g_origImc == nullptr) {
            g_origImc = prev;
            g_origImcSaved = true;
        }
    } else if (!g_origImcSaved) {
        g_origImc = nullptr;
        g_origImcSaved = true;
    }
}

void RestoreImeForWindow(HWND hwnd) {
    if (hwnd && IsWindow(hwnd) && g_origImcSaved && g_origImc != nullptr && g_immAssociateContext) {
        g_immAssociateContext(hwnd, g_origImc);
    }
    g_origImc = nullptr;
    g_origImcSaved = false;
}

LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_focusActive.load(std::memory_order_acquire) && hwnd == g_targetHwnd) {
        switch (msg) {
        case WM_ACTIVATEAPP:
            if (wParam == FALSE) {
                g_suppressedCount.fetch_add(1, std::memory_order_relaxed);
                return 0;
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                g_suppressedCount.fetch_add(1, std::memory_order_relaxed);
                return 0;
            }
            break;
        case WM_SYSCOMMAND: {
            const WPARAM cmd = wParam & 0xFFF0;
            if (cmd == SC_MINIMIZE) {
                g_suppressedCount.fetch_add(1, std::memory_order_relaxed);
                return 0;
            }
            break;
        }
        case WM_KILLFOCUS:
            g_suppressedCount.fetch_add(1, std::memory_order_relaxed);
            return 0;
        case WM_NCACTIVATE:
            if (wParam == FALSE) {
                g_suppressedCount.fetch_add(1, std::memory_order_relaxed);
                return TRUE;
            }
            break;
        case WM_SETFOCUS:
        case WM_INPUTLANGCHANGE:
            DisableImeForWindow(hwnd);
            break;
        case WM_IME_SETCONTEXT:
            lParam = 0;
            return 0;
        case WM_IME_STARTCOMPOSITION:
        case WM_IME_COMPOSITION:
            return 0;
        default:
            break;
        }
    }

    WNDPROC orig = g_origWndProc;
    if (orig) {
        return g_isUnicode
            ? CallWindowProcW(orig, hwnd, msg, wParam, lParam)
            : CallWindowProcA(orig, hwnd, msg, wParam, lParam);
    }
    return g_isUnicode
        ? DefWindowProcW(hwnd, msg, wParam, lParam)
        : DefWindowProcA(hwnd, msg, wParam, lParam);
}

} // namespace

WindowFocus& WindowFocus::Instance() {
    static WindowFocus* instance = new WindowFocus();
    return *instance;
}

void WindowFocus::Attach(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_focusMutex);
    if (g_targetHwnd == hwnd && g_origWndProc != nullptr) {
        g_focusActive.store(true, std::memory_order_release);
        return;
    }

    // Detach previous if window changed
    if (g_targetHwnd && g_targetHwnd != hwnd && IsWindow(g_targetHwnd) && g_origWndProc) {
        LONG_PTR current = g_isUnicode
            ? GetWindowLongPtrW(g_targetHwnd, GWLP_WNDPROC)
            : GetWindowLongPtrA(g_targetHwnd, GWLP_WNDPROC);
        if (current == reinterpret_cast<LONG_PTR>(&HookedWndProc)) {
            if (g_isUnicode) {
                SetWindowLongPtrW(g_targetHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
            } else {
                SetWindowLongPtrA(g_targetHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
            }
        }
        RestoreImeForWindow(g_targetHwnd);
        g_targetHwnd = nullptr;
        g_origWndProc = nullptr;
    }

    g_isUnicode = (IsWindowUnicode(hwnd) != FALSE);
    LONG_PTR prev = g_isUnicode
        ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HookedWndProc))
        : SetWindowLongPtrA(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&HookedWndProc));

    if (prev != 0) {
        const BOOL wasMinimized = g_origIsIconic ? g_origIsIconic(hwnd) : IsIconic(hwnd);
        g_targetHwnd = hwnd;
        g_atomicTargetHwnd.store(hwnd, std::memory_order_release);
        g_origWndProc = reinterpret_cast<WNDPROC>(prev);
        InstallIsIconicHook();
        g_focusActive.store(true, std::memory_order_release);
        DisableImeForWindow(hwnd);
        if (wasMinimized) {
            ShowWindow(hwnd, SW_RESTORE);
            LOG_INFO("WindowFocus: restored already-minimized HWND=%p for VR", hwnd);
        }
        LOG_INFO("WindowFocus: attached to HWND=%p (%s, IME disabled)", hwnd, g_isUnicode ? "Unicode" : "ANSI");
    } else {
        LOG_WARN("WindowFocus: SetWindowLongPtr failed for HWND=%p (err=%lu)", hwnd, GetLastError());
    }
}

void WindowFocus::Detach() {
    g_focusActive.store(false, std::memory_order_release);

    std::lock_guard<std::mutex> lock(g_focusMutex);
    if (g_targetHwnd && IsWindow(g_targetHwnd)) {
        if (g_origWndProc) {
            LONG_PTR current = g_isUnicode
                ? GetWindowLongPtrW(g_targetHwnd, GWLP_WNDPROC)
                : GetWindowLongPtrA(g_targetHwnd, GWLP_WNDPROC);
            if (current == reinterpret_cast<LONG_PTR>(&HookedWndProc)) {
                if (g_isUnicode) {
                    SetWindowLongPtrW(g_targetHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
                } else {
                    SetWindowLongPtrA(g_targetHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_origWndProc));
                }
                LOG_INFO("WindowFocus: restored original WndProc on HWND=%p (suppressed=%llu)",
                         g_targetHwnd, g_suppressedCount.load(std::memory_order_relaxed));
            } else {
                LOG_WARN("WindowFocus: WndProc was chained by another module; leaving pass-through active");
            }
            RestoreImeForWindow(g_targetHwnd);
        }
    }
    RemoveIsIconicHook();
    g_atomicTargetHwnd.store(nullptr, std::memory_order_release);
    g_targetHwnd = nullptr;
    g_origWndProc = nullptr;
}

bool WindowFocus::IsAttached() const {
    return g_focusActive.load(std::memory_order_acquire) && g_targetHwnd != nullptr;
}

bool WindowFocus::IsCloaked() const {
    return false;
}

uint64_t WindowFocus::GetSuppressedCount() const {
    return g_suppressedCount.load(std::memory_order_relaxed);
}

} // namespace bf1vr
