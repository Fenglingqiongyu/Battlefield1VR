#include <Windows.h>
#include "proxy/dxgi_proxy.h"
#include "hook/dx11_hook.h"

namespace {

DWORD WINAPI DelayedInitWorker(LPVOID) {
    bf1vr::RunDelayedInitAndControlLoop();
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpvReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        bf1vr::g_hModule = hModule;
        HANDLE hThread = CreateThread(nullptr, 0, DelayedInitWorker, nullptr, 0, nullptr);
        if (hThread) {
            CloseHandle(hThread);
        }
        return TRUE;
    }

    if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        // When the process is terminating, never touch OpenVR, COM, or mutexes.
        if (lpvReserved != nullptr) {
            return TRUE;
        }
        bf1vr::RequestSafeUnloadAndWait();
        return TRUE;
    }

    return TRUE;
}
