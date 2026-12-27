#pragma once

#include <Windows.h>
#include <string>

namespace bf1vr {

extern HMODULE g_hModule;

/// Returns the directory containing our dxgi.dll (without trailing backslash).
std::wstring GetThisModuleDir();

} // namespace bf1vr

extern "C" {
void ResolveRealDxgiExports();
}
