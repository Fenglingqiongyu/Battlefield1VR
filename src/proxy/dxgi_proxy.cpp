#include "proxy/dxgi_proxy.h"

namespace bf1vr {

HMODULE g_hModule = nullptr;

std::wstring GetThisModuleDir() {
    wchar_t path[MAX_PATH] = {};
    if (!g_hModule) {
        return L"";
    }
    DWORD len = GetModuleFileNameW(g_hModule, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return L"";
    }
    std::wstring full(path, len);
    size_t pos = full.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return L"";
    }
    return full.substr(0, pos);
}

} // namespace bf1vr

extern "C" {
void* g_orig_ApplyCompatResolutionQuirking = nullptr;
void* g_orig_CompatString = nullptr;
void* g_orig_CompatValue = nullptr;
void* g_orig_DXGIDumpJournal = nullptr;
void* g_orig_PIXBeginCapture = nullptr;
void* g_orig_PIXEndCapture = nullptr;
void* g_orig_PIXGetCaptureState = nullptr;
void* g_orig_SetAppCompatStringPointer = nullptr;
void* g_orig_UpdateHMDEmulationStatus = nullptr;
void* g_orig_CreateDXGIFactory = nullptr;
void* g_orig_CreateDXGIFactory1 = nullptr;
void* g_orig_CreateDXGIFactory2 = nullptr;
void* g_orig_DXGID3D10CreateDevice = nullptr;
void* g_orig_DXGID3D10CreateLayeredDevice = nullptr;
void* g_orig_DXGID3D10GetLayeredDeviceSize = nullptr;
void* g_orig_DXGID3D10RegisterLayers = nullptr;
void* g_orig_DXGIDeclareAdapterRemovalSupport = nullptr;
void* g_orig_DXGIDisableVBlankVirtualization = nullptr;
void* g_orig_DXGIGetDebugInterface1 = nullptr;
void* g_orig_DXGIReportAdapterConfiguration = nullptr;
} // extern "C"

namespace {

INIT_ONCE g_dxgiInitOnce = INIT_ONCE_STATIC_INIT;
HMODULE g_realDxgiModule = nullptr;

struct DxgiExportEntry {
    const char* name;
    void** target;
};

const DxgiExportEntry kDxgiExports[] = {
    {"ApplyCompatResolutionQuirking", &g_orig_ApplyCompatResolutionQuirking},
    {"CompatString", &g_orig_CompatString},
    {"CompatValue", &g_orig_CompatValue},
    {"DXGIDumpJournal", &g_orig_DXGIDumpJournal},
    {"PIXBeginCapture", &g_orig_PIXBeginCapture},
    {"PIXEndCapture", &g_orig_PIXEndCapture},
    {"PIXGetCaptureState", &g_orig_PIXGetCaptureState},
    {"SetAppCompatStringPointer", &g_orig_SetAppCompatStringPointer},
    {"UpdateHMDEmulationStatus", &g_orig_UpdateHMDEmulationStatus},
    {"CreateDXGIFactory", &g_orig_CreateDXGIFactory},
    {"CreateDXGIFactory1", &g_orig_CreateDXGIFactory1},
    {"CreateDXGIFactory2", &g_orig_CreateDXGIFactory2},
    {"DXGID3D10CreateDevice", &g_orig_DXGID3D10CreateDevice},
    {"DXGID3D10CreateLayeredDevice", &g_orig_DXGID3D10CreateLayeredDevice},
    {"DXGID3D10GetLayeredDeviceSize", &g_orig_DXGID3D10GetLayeredDeviceSize},
    {"DXGID3D10RegisterLayers", &g_orig_DXGID3D10RegisterLayers},
    {"DXGIDeclareAdapterRemovalSupport", &g_orig_DXGIDeclareAdapterRemovalSupport},
    {"DXGIDisableVBlankVirtualization", &g_orig_DXGIDisableVBlankVirtualization},
    {"DXGIGetDebugInterface1", &g_orig_DXGIGetDebugInterface1},
    {"DXGIReportAdapterConfiguration", &g_orig_DXGIReportAdapterConfiguration},
};

BOOL CALLBACK InitRealDxgiCallback(PINIT_ONCE, PVOID, PVOID*) {
    std::wstring dir = bf1vr::GetThisModuleDir();
    if (!dir.empty()) {
        std::wstring origOverride = dir + L"\\dxgi_orig.dll";
        if (GetFileAttributesW(origOverride.c_str()) != INVALID_FILE_ATTRIBUTES) {
            g_realDxgiModule = LoadLibraryW(origOverride.c_str());
        }
    }

    if (!g_realDxgiModule) {
        wchar_t sysDir[MAX_PATH] = {};
        UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (sysLen > 0 && sysLen < MAX_PATH) {
            std::wstring sysDxgi = std::wstring(sysDir, sysLen) + L"\\dxgi.dll";
            g_realDxgiModule = LoadLibraryW(sysDxgi.c_str());
        }
    }

    if (g_realDxgiModule) {
        for (const auto& entry : kDxgiExports) {
            *entry.target = reinterpret_cast<void*>(GetProcAddress(g_realDxgiModule, entry.name));
        }
    }
    return TRUE;
}

} // namespace

extern "C" void ResolveRealDxgiExports() {
    InitOnceExecuteOnce(&g_dxgiInitOnce, InitRealDxgiCallback, nullptr, nullptr);
}
