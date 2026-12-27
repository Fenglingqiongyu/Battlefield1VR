#include "control/control_pipe.h"
#include "control/watchpoint.h"
#include "core/logger.h"
#include "game/bf1_camera.h"
#include "game/bf1_camera_hook.h"
#include "hook/dx11_hook.h"
#include "hook/swap_chain_size.h"
#include "hook/window_focus.h"
#include "input/infantry_controls.h"
#include "vr/openxr_bridge.h"

#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace bf1vr {

namespace {

constexpr const wchar_t* kPipeName = L"\\\\.\\pipe\\bf1vr";

Config g_pipeCfg{};
std::atomic<bool> g_stopPipe{false};
HANDLE g_pipeThread = nullptr;

bool GetMainExeRange(uintptr_t& outBase, uint32_t& outSize) {
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) {
        return false;
    }
    outBase = reinterpret_cast<uintptr_t>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(outBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(outBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    outSize = nt->OptionalHeader.SizeOfImage;
    return true;
}

std::string BytesToHex(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

bool ParseHexU64(const std::string& s, uint64_t& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, 16);
    if (end == s.c_str() || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(v);
    return true;
}

std::string HandleCommand(const std::string& line) {
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    if (cmd.empty()) {
        return "ERR empty command";
    }

    if (cmd == "status") {
        uintptr_t base = 0;
        uint32_t size = 0;
        GetMainExeRange(base, size);
        char buf[512];
        std::snprintf(
            buf,
            sizeof(buf),
            "OK pid=%lu base=0x%llX size=0x%X focus_attached=%d focus_suppressed=%llu present=%llu resize=%llu cam_valid=%d %s",
            GetCurrentProcessId(),
            static_cast<unsigned long long>(base),
            size,
            WindowFocus::Instance().IsAttached() ? 1 : 0,
            static_cast<unsigned long long>(WindowFocus::Instance().GetSuppressedCount()),
            static_cast<unsigned long long>(GetPresentCallCount()),
            static_cast<unsigned long long>(GetResizeCallCount()),
            CameraMonitor::Instance().IsLastSnapshotValid() ? 1 : 0,
            OpenXRBridge::Instance().GetStatusSummary().c_str());
        return std::string(buf);
    }

    if (cmd == "camera") {
        CameraSnapshot snap = CameraMonitor::Instance().ReadCameraSnapshot();
        return "OK " + CameraMonitor::Instance().FormatSnapshot(snap);
    }

    if (cmd == "ipd") {
        float val = 0.0f;
        if (!(iss >> val) || val < 0.060f || val > 0.068f) {
            return "ERR usage: ipd <meters(0.060..0.068)>";
        }
        SetLiveIpdMeters(val, false);
        char resp[64];
        std::snprintf(resp, sizeof(resp), "OK ipd=%.3f", GetLiveIpdMeters());
        return std::string(resp);
    }

    if (cmd == "fovdeg") {
        float val = 0.0f;
        if (!(iss >> val) || val < 60.0f || val > 180.0f) {
            return "ERR usage: fovdeg <60..180>";
        }
        SetLiveStereoFovDeg(val);
        char resp[64];
        std::snprintf(resp, sizeof(resp), "OK fovdeg=%.1f", GetLiveStereoFovDeg());
        return std::string(resp);
    }

    if (cmd == "dof") {
        int val = 0;
        if (!(iss >> val) || (val != 3 && val != 6)) {
            return "ERR usage: dof 3|6";
        }
        SetLive6DoF(val == 6);
        return (val == 6) ? "OK dof=6" : "OK dof=3";
    }

    if (cmd == "stereo") {
        char resp[384];
        std::snprintf(
            resp,
            sizeof(resp),
            "OK hook=%d active=%d ipd=%.3f dof=%d fov_scale=%.2f pose_depth=%d override_fov=%d %s",
            CameraHook::Instance().IsHookInstalled() ? 1 : 0,
            CameraHook::Instance().IsStereoActive() ? 1 : 0,
            GetLiveIpdMeters(),
            GetLive6DoF() ? 6 : 3,
            GetLiveFovScale(),
            GetLivePoseQueueDepth(),
            GetLiveOverrideFov() ? 1 : 0,
            OpenXRBridge::Instance().GetStereoStatusSummary().c_str());
        return std::string(resp);
    }

    if (cmd == "fovscale") {
        float val = 0.0f;
        if (!(iss >> val) || val < 0.65f || val > 1.05f) {
            return "ERR usage: fovscale <0.65..1.05>";
        }
        SetLiveFovScale(val);
        char resp[64];
        std::snprintf(resp, sizeof(resp), "OK fovscale=%.2f", GetLiveFovScale());
        return std::string(resp);
    }

    if (cmd == "posedepth") {
        int val = 0;
        if (!(iss >> val) || val < 1 || val > 4) {
            return "ERR usage: posedepth <1..4>";
        }
        SetLivePoseQueueDepth(val);
        char resp[64];
        std::snprintf(resp, sizeof(resp), "OK posedepth=%d", GetLivePoseQueueDepth());
        return std::string(resp);
    }

    if (cmd == "snapturn") {
        int val = 0;
        if (!(iss >> val) || (val != 0 && val != 1)) {
            return "ERR usage: snapturn 0|1";
        }
        SetLiveSnapTurn(val != 0);
        return (val != 0) ? "OK snapturn=1" : "OK snapturn=0";
    }

    if (cmd == "turnspeed") {
        float val = 0.0f;
        if (!(iss >> val) || val < 50.0f || val > 5000.0f) {
            return "ERR usage: turnspeed <50..5000>";
        }
        SetLiveTurnSpeed(val);
        char resp[64];
        std::snprintf(resp, sizeof(resp), "OK turnspeed=%.1f", GetLiveTurnSpeed());
        return std::string(resp);
    }

    if (cmd == "controls") {
        char resp[192];
        std::snprintf(
            resp,
            sizeof(resp),
            "OK enabled=%d snapturn=%d turnspeed=%.1f held_mask=0x%X",
            GetLiveInfantryControls() ? 1 : 0,
            GetLiveSnapTurn() ? 1 : 0,
            GetLiveTurnSpeed(),
            InfantryControls::Instance().GetHeldMask());
        return std::string(resp);
    }

    if (cmd == "perf") {
        char resp[384];
        std::snprintf(
            resp,
            sizeof(resp),
            "OK vsize=%d size_hook=%d %s",
            SwapChainSizeHook::Instance().GetVirtualSize(),
            SwapChainSizeHook::Instance().IsActive() ? 1 : 0,
            OpenXRBridge::Instance().GetPerfSummary().c_str());
        return std::string(resp);
    }

    if (cmd == "save") {
        return SaveLiveConfig() ? "OK saved" : "ERR SaveStereoConfig failed";
    }

    if (cmd == "panel") {
        bool open = OpenXRBridge::Instance().TogglePanel();
        return open ? "OK panel=1" : "OK panel=0";
    }

    if (cmd == "headaim") {
        int val = 0;
        if (!(iss >> val) || (val != 0 && val != 1)) {
            return "ERR usage: headaim 0|1";
        }
        SetLiveHeadAim(val != 0);
        return (val != 0) ? "OK headaim=1" : "OK headaim=0";
    }

    if (cmd == "cloak") {
        int val = 0;
        if (!(iss >> val) || (val != 0 && val != 1)) {
            return "ERR usage: cloak 0|1";
        }
        SetLiveDesktopCloak(val != 0);
        return (val != 0) ? "OK cloak=1" : "OK cloak=0";
    }

    if (cmd == "mode") {
        std::string arg;
        iss >> arg;
        if (arg == "theater") {
            OpenXRBridge::Instance().SetMode(VRMode::Theater);
            return "OK mode=theater";
        }
        if (arg == "projection") {
            OpenXRBridge::Instance().SetMode(VRMode::Projection);
            return "OK mode=projection";
        }
        if (arg == "toggle") {
            VRMode m = OpenXRBridge::Instance().ToggleMode();
            return (m == VRMode::Theater) ? "OK mode=theater" : "OK mode=projection";
        }
        return "ERR usage: mode theater|projection|toggle";
    }

    if (cmd == "recenter") {
        OpenXRBridge::Instance().Recenter(g_pipeCfg.theaterDistance);
        return "OK recentered";
    }

    if (cmd == "peek") {
        std::string addrStr;
        size_t len = 0;
        if (!(iss >> addrStr >> len)) {
            return "ERR usage: peek <hex_addr> <len>";
        }
        uint64_t addr = 0;
        if (!ParseHexU64(addrStr, addr) || addr == 0) {
            return "ERR invalid hex_addr";
        }
        if (len == 0 || len > 65536) {
            return "ERR len must be 1..65536";
        }
        std::vector<uint8_t> buf(len);
        SIZE_T bytesRead = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf.data(), len, &bytesRead) ||
            bytesRead != len) {
            return "ERR ReadProcessMemory failed";
        }
        return "OK " + BytesToHex(buf.data(), len);
    }

    if (cmd == "peekmany") {
        size_t len = 0;
        if (!(iss >> len) || len == 0 || len > 2048) {
            return "ERR usage: peekmany <len(1..2048)> <hex_addr1> ...";
        }
        std::string addrStr;
        std::string out = "OK";
        std::vector<uint8_t> buf(len);
        size_t count = 0;
        while (iss >> addrStr && count < 256) {
            ++count;
            uint64_t addr = 0;
            if (!ParseHexU64(addrStr, addr) || addr == 0) {
                out += " " + addrStr + "=ERR";
                continue;
            }
            SIZE_T bytesRead = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf.data(), len, &bytesRead) ||
                bytesRead != len) {
                out += " " + addrStr + "=ERR";
            } else {
                out += " " + addrStr + "=" + BytesToHex(buf.data(), len);
            }
        }
        return (count > 0) ? out : "ERR no addresses given";
    }

    if (cmd == "dump") {
        std::string path;
        std::getline(iss >> std::ws, path);
        if (path.empty()) {
            return "ERR usage: dump <path>";
        }
        if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
            path = path.substr(1, path.size() - 2);
        }

        uintptr_t base = 0;
        uint32_t size = 0;
        if (!GetMainExeRange(base, size) || size == 0) {
            return "ERR failed to inspect main PE header";
        }

        HANDLE hFile = CreateFileA(
            path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) {
            return "ERR CreateFileA failed";
        }

        constexpr size_t kPageSize = 4096;
        uint8_t page[kPageSize];
        uint32_t unreadablePages = 0;
        uint32_t writtenTotal = 0;

        for (uint32_t offset = 0; offset < size; offset += static_cast<uint32_t>(kPageSize)) {
            uint32_t chunk = std::min<uint32_t>(static_cast<uint32_t>(kPageSize), size - offset);
            std::memset(page, 0, chunk);
            SIZE_T bytesRead = 0;
            if (!ReadProcessMemory(
                    GetCurrentProcess(),
                    reinterpret_cast<LPCVOID>(base + offset),
                    page,
                    chunk,
                    &bytesRead)) {
                ++unreadablePages;
            }
            DWORD written = 0;
            if (!WriteFile(hFile, page, chunk, &written, nullptr) || written != chunk) {
                CloseHandle(hFile);
                return "ERR WriteFile failed";
            }
            writtenTotal += chunk;
        }
        CloseHandle(hFile);

        char resp[256];
        std::snprintf(
            resp,
            sizeof(resp),
            "OK dumped=%u base=0x%llX size=0x%X unreadable_pages=%u",
            writtenTotal,
            static_cast<unsigned long long>(base),
            size,
            unreadablePages);
        return std::string(resp);
    }

    if (cmd == "watch") {
        std::string addrStr;
        uint32_t len = 8;
        uint32_t ms = 1000;
        if (!(iss >> addrStr)) {
            return "ERR usage: watch <hex_addr> [len=8] [ms=1000]";
        }
        uint64_t addr = 0;
        if (!ParseHexU64(addrStr, addr) || addr == 0) {
            return "ERR invalid hex_addr";
        }
        iss >> len;
        iss >> ms;
        return RunHardwareWriteWatch(addr, len, ms);
    }

    return "ERR unknown command: " + cmd;
}

DWORD WINAPI PipeServerThread(LPVOID) {
    while (!g_stopPipe.load(std::memory_order_acquire)) {
        HANDLE hPipe = CreateNamedPipeW(
            kPipeName,
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1,
            65536,
            65536,
            0,
            nullptr);
        if (hPipe == INVALID_HANDLE_VALUE) {
            Sleep(100);
            continue;
        }

        BOOL connected = ConnectNamedPipe(hPipe, nullptr)
            ? TRUE
            : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (!connected || g_stopPipe.load(std::memory_order_acquire)) {
            CloseHandle(hPipe);
            continue;
        }

        std::string accum;
        char buf[4096];
        DWORD bytesRead = 0;
        while (!g_stopPipe.load(std::memory_order_acquire) &&
               ReadFile(hPipe, buf, sizeof(buf), &bytesRead, nullptr) &&
               bytesRead > 0) {
            accum.append(buf, bytesRead);
            size_t nl = std::string::npos;
            while ((nl = accum.find('\n')) != std::string::npos) {
                std::string line = accum.substr(0, nl);
                accum.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                std::string reply = HandleCommand(line) + "\n";
                DWORD written = 0;
                WriteFile(hPipe, reply.data(), static_cast<DWORD>(reply.size()), &written, nullptr);
            }
        }

        FlushFileBuffers(hPipe);
        DisconnectNamedPipe(hPipe);
        CloseHandle(hPipe);
    }
    return 0;
}

} // namespace

ControlPipe& ControlPipe::Instance() {
    static ControlPipe* instance = new ControlPipe();
    return *instance;
}

void ControlPipe::Start(const Config& cfg) {
    if (!cfg.enablePipe || g_pipeThread != nullptr) {
        return;
    }
    g_pipeCfg = cfg;
    g_stopPipe.store(false, std::memory_order_release);
    g_pipeThread = CreateThread(nullptr, 0, PipeServerThread, nullptr, 0, nullptr);
    if (g_pipeThread) {
        LOG_INFO("ControlPipe: listening on \\\\.\\pipe\\bf1vr (local-only)");
    } else {
        LOG_WARN("ControlPipe: CreateThread failed (%lu)", GetLastError());
    }
}

void ControlPipe::Stop() {
    if (!g_pipeThread) {
        return;
    }
    g_stopPipe.store(true, std::memory_order_release);

    // Wake blocking ConnectNamedPipe by briefly opening a client handle
    HANDLE wake = CreateFileW(
        kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (wake != INVALID_HANDLE_VALUE) {
        CloseHandle(wake);
    } else {
        CancelSynchronousIo(g_pipeThread);
    }

    WaitForSingleObject(g_pipeThread, 2000);
    CloseHandle(g_pipeThread);
    g_pipeThread = nullptr;
    LOG_INFO("ControlPipe: stopped");
}

} // namespace bf1vr
