#include "core/config.h"
#include "proxy/dxgi_proxy.h"

#include <Windows.h>
#include <cwchar>
#include <fstream>
#include <sstream>

namespace bf1vr {

namespace {

std::wstring Trim(const std::wstring& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == L' ' || s[start] == L'\t' || s[start] == L'\r' || s[start] == L'\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == L' ' || s[end - 1] == L'\t' || s[end - 1] == L'\r' || s[end - 1] == L'\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::vector<std::wstring> SplitCsv(const std::wstring& csv) {
    std::vector<std::wstring> out;
    size_t pos = 0;
    while (pos <= csv.size()) {
        size_t comma = csv.find(L',', pos);
        if (comma == std::wstring::npos) {
            std::wstring item = Trim(csv.substr(pos));
            if (!item.empty()) {
                out.push_back(item);
            }
            break;
        }
        std::wstring item = Trim(csv.substr(pos, comma - pos));
        if (!item.empty()) {
            out.push_back(item);
        }
        pos = comma + 1;
    }
    return out;
}

int ReadIniInt(const std::wstring& iniPath, const wchar_t* section, const wchar_t* key, int defaultVal) {
    wchar_t buf[64] = {};
    DWORD len = GetPrivateProfileStringW(section, key, L"", buf, 64, iniPath.c_str());
    if (len == 0) {
        return defaultVal;
    }
    wchar_t* endPtr = nullptr;
    long val = wcstol(buf, &endPtr, 0);
    if (endPtr == buf) {
        return defaultVal;
    }
    return static_cast<int>(val);
}

float ReadIniFloat(const std::wstring& iniPath, const wchar_t* section, const wchar_t* key, float defaultVal) {
    wchar_t buf[64] = {};
    DWORD len = GetPrivateProfileStringW(section, key, L"", buf, 64, iniPath.c_str());
    if (len == 0) {
        return defaultVal;
    }
    wchar_t* endPtr = nullptr;
    float val = wcstof(buf, &endPtr);
    if (endPtr == buf) {
        return defaultVal;
    }
    return val;
}

struct BindingDef {
    VrInputSlot slot;
    const wchar_t* keyName;
    const wchar_t* defaultAction;
};

const BindingDef kBindingDefs[] = {
    {VrInputSlot::LeftTrigger,       L"LeftTrigger",       L"RMB"},
    {VrInputSlot::LeftGrip,          L"LeftGrip",          L"G"},
    {VrInputSlot::LeftX,             L"LeftX",             L"R"},
    {VrInputSlot::LeftY,             L"LeftY",             L"WEAPON_CYCLE"},
    {VrInputSlot::LeftStickClick,    L"LeftStickClick",    L"LSHIFT"},
    {VrInputSlot::LeftStickTouch,    L"LeftStickTouch",    L"NONE"},
    {VrInputSlot::LeftTriggerTouch,  L"LeftTriggerTouch",  L"NONE"},
    {VrInputSlot::LeftXTouch,        L"LeftXTouch",        L"NONE"},
    {VrInputSlot::LeftYTouch,        L"LeftYTouch",        L"NONE"},
    {VrInputSlot::RightTrigger,      L"RightTrigger",      L"LMB"},
    {VrInputSlot::RightGrip,         L"RightGrip",         L"E"},
    {VrInputSlot::RightA,            L"RightA",            L"SPACE"},
    {VrInputSlot::RightB,            L"RightB",            L"R"},
    {VrInputSlot::RightStickClick,   L"RightStickClick",   L"F"},
    {VrInputSlot::RightStickTouch,   L"RightStickTouch",   L"NONE"},
    {VrInputSlot::RightTriggerTouch, L"RightTriggerTouch", L"NONE"},
    {VrInputSlot::RightATouch,       L"RightATouch",       L"NONE"},
    {VrInputSlot::RightBTouch,       L"RightBTouch",       L"NONE"},
};

uint16_t VkToScanCode(UINT vk) {
    return static_cast<uint16_t>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
}

} // namespace

BindAction ParseBindAction(const std::wstring& rawToken) {
    std::wstring tok = Trim(rawToken);
    if (tok.size() > 5 && _wcsnicmp(tok.c_str(), L"HOLD:", 5) == 0) {
        tok = Trim(tok.substr(5));
    }
    if (tok.empty() || _wcsicmp(tok.c_str(), L"NONE") == 0) {
        return {BindActionKind::None, 0};
    }
    if (_wcsicmp(tok.c_str(), L"LMB") == 0) {
        return {BindActionKind::Lmb, 0};
    }
    if (_wcsicmp(tok.c_str(), L"RMB") == 0) {
        return {BindActionKind::Rmb, 0};
    }
    if (_wcsicmp(tok.c_str(), L"MMB") == 0) {
        return {BindActionKind::Mmb, 0};
    }
    if (_wcsicmp(tok.c_str(), L"WEAPON_CYCLE") == 0) {
        return {BindActionKind::WeaponCycle, 0};
    }
    if (tok.size() > 3 && (_wcsnicmp(tok.c_str(), L"SC:", 3) == 0)) {
        wchar_t* endPtr = nullptr;
        unsigned long sc = wcstoul(tok.c_str() + 3, &endPtr, 0);
        if (endPtr != tok.c_str() + 3 && sc > 0 && sc <= 0xFF) {
            return {BindActionKind::KeyScan, static_cast<uint16_t>(sc)};
        }
        return {BindActionKind::None, 0};
    }
    if (tok.size() == 1) {
        wchar_t ch = towupper(tok[0]);
        if ((ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9')) {
            uint16_t sc = VkToScanCode(static_cast<UINT>(ch));
            if (sc != 0) {
                return {BindActionKind::KeyScan, sc};
            }
        }
    }

    struct NamedKey { const wchar_t* name; uint16_t scan; };
    static const NamedKey kNamedKeys[] = {
        {L"ESC",       0x01},
        {L"ESCAPE",    0x01},
        {L"MINUS",     0x0C},
        {L"EQUALS",    0x0D},
        {L"BACKSPACE", 0x0E},
        {L"BKSP",      0x0E},
        {L"TAB",       0x0F},
        {L"LBRACKET",  0x1A},
        {L"RBRACKET",  0x1B},
        {L"ENTER",     0x1C},
        {L"LCTRL",     0x1D},
        {L"SEMICOLON", 0x27},
        {L"QUOTE",     0x28},
        {L"GRAVE",     0x29},
        {L"TILDE",     0x29},
        {L"LSHIFT",    0x2A},
        {L"BACKSLASH", 0x2B},
        {L"COMMA",     0x33},
        {L"PERIOD",    0x34},
        {L"SLASH",     0x35},
        {L"RSHIFT",    0x36},
        {L"LALT",      0x38},
        {L"SPACE",     0x39},
        {L"CAPSLOCK",  0x3A},
        {L"CAPS",      0x3A},
        {L"F1",        0x3B},
        {L"F2",        0x3C},
        {L"F3",        0x3D},
        {L"F4",        0x3E},
        {L"F5",        0x3F},
        {L"F6",        0x40},
        {L"F7",        0x41},
        {L"F8",        0x42},
        {L"F9",        0x43},
        {L"F10",       0x44},
        {L"F11",       0x57},
        {L"F12",       0x58},
        {L"HOME",      0xE047},
        {L"UP",        0xE048},
        {L"PGUP",      0xE049},
        {L"LEFT",      0xE04B},
        {L"RIGHT",     0xE04D},
        {L"END",       0xE04F},
        {L"DOWN",      0xE050},
        {L"PGDN",      0xE051},
        {L"INSERT",    0xE052},
        {L"DELETE",    0xE053},
    };
    for (const auto& nk : kNamedKeys) {
        if (_wcsicmp(tok.c_str(), nk.name) == 0) {
            return {BindActionKind::KeyScan, nk.scan};
        }
    }
    return {BindActionKind::None, 0};
}

VrInputSlot ParseInputSlot(const std::wstring& rawToken) {
    std::wstring tok = Trim(rawToken);
    if (tok.empty() || _wcsicmp(tok.c_str(), L"NONE") == 0) {
        return VrInputSlot::Count;
    }
    for (const auto& def : kBindingDefs) {
        if (_wcsicmp(tok.c_str(), def.keyName) == 0) {
            return def.slot;
        }
    }
    return VrInputSlot::Count;
}

void InitDefaultBindings(Config& cfg) {
    for (const auto& def : kBindingDefs) {
        const size_t idx = static_cast<size_t>(def.slot);
        cfg.bindings[idx] = ParseBindAction(def.defaultAction);
        cfg.holdBindings[idx] = {BindActionKind::None, 0};
    }
}

void InitDefaultTheaterShortcuts(Config& cfg) {
    cfg.theaterShortcuts.clear();
    ParseTheaterShortcutsText(
        L"ESC,button,\x83DC\x5355; TAB,switch,\x8BA1\x5206\x677F; J,button,\x804A\x5929",
        cfg.theaterShortcuts);
}

void ParseTheaterShortcutsText(const std::wstring& text, std::vector<TheaterShortcutItem>& outItems) {
    // 兼容换行与分号分隔，逐条解析“按键,类型,显示名称”
    auto parseOneEntry = [&outItems](const std::wstring& rawEntry) {
        std::wstring entry = Trim(rawEntry);
        if (entry.empty() || entry[0] == L';' || entry[0] == L'#') {
            return;
        }
        // 支持 Shortcuts=... 或 Item1=... 写法，去掉等号前的键名
        const size_t eqPos = entry.find(L'=');
        const size_t firstComma = entry.find(L',');
        if (eqPos != std::wstring::npos && (firstComma == std::wstring::npos || eqPos < firstComma)) {
            entry = Trim(entry.substr(eqPos + 1));
            if (entry.empty()) {
                return;
            }
        }

        const size_t c1 = entry.find(L',');
        if (c1 == std::wstring::npos) {
            return;
        }
        std::wstring keyTok = Trim(entry.substr(0, c1));
        std::wstring rest = entry.substr(c1 + 1);
        std::wstring typeTok;
        std::wstring labelTok;
        const size_t c2 = rest.find(L',');
        if (c2 == std::wstring::npos) {
            typeTok = Trim(rest);
            labelTok = keyTok;
        } else {
            typeTok = Trim(rest.substr(0, c2));
            labelTok = Trim(rest.substr(c2 + 1));
            if (labelTok.empty()) {
                labelTok = keyTok;
            }
        }

        const BindAction act = ParseBindAction(keyTok);
        if (act.kind != BindActionKind::KeyScan || act.scanCode == 0) {
            return;
        }

        TheaterShortcutItem item{};
        item.scanCode = act.scanCode;
        item.kind = (_wcsicmp(typeTok.c_str(), L"switch") == 0)
            ? TheaterShortcutKind::Switch
            : TheaterShortcutKind::Button;
        item.keyName = keyTok;
        item.label = labelTok;
        outItems.push_back(std::move(item));
    };

    size_t pos = 0;
    while (pos < text.size()) {
        size_t lineEnd = text.find_first_of(L"\r\n", pos);
        if (lineEnd == std::wstring::npos) {
            lineEnd = text.size();
        }
        std::wstring line = Trim(text.substr(pos, lineEnd - pos));
        pos = lineEnd + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') {
            continue;
        }
        // 单行内若含分号，则按分号拆分为多条快捷键
        size_t segPos = 0;
        while (segPos <= line.size()) {
            size_t semi = line.find(L';', segPos);
            if (semi == std::wstring::npos) {
                parseOneEntry(line.substr(segPos));
                break;
            }
            parseOneEntry(line.substr(segPos, semi - segPos));
            segPos = semi + 1;
        }
    }
}

namespace {

// 以 UTF-8 / UTF-16LE / ANSI 自动识别方式读取 INI 全文，确保中文按钮名称不乱码
bool ReadIniFileUnicode(const std::wstring& iniPath, std::wstring& outText) {
    std::ifstream ifs(iniPath, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (raw.empty()) {
        outText.clear();
        return true;
    }

    // UTF-16 LE BOM
    if (raw.size() >= 2 &&
        static_cast<unsigned char>(raw[0]) == 0xFF &&
        static_cast<unsigned char>(raw[1]) == 0xFE) {
        const size_t wlen = (raw.size() - 2) / 2;
        outText.resize(wlen);
        if (wlen > 0) {
            std::memcpy(outText.data(), raw.data() + 2, wlen * 2);
        }
        return true;
    }

    const char* src = raw.data();
    int srcLen = static_cast<int>(raw.size());
    bool hasUtf8Bom = false;
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        src += 3;
        srcLen -= 3;
        hasUtf8Bom = true;
    }

    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, srcLen, nullptr, 0);
    if (wlen > 0 || hasUtf8Bom) {
        if (wlen <= 0) {
            wlen = MultiByteToWideChar(CP_UTF8, 0, src, srcLen, nullptr, 0);
        }
        if (wlen > 0) {
            outText.resize(static_cast<size_t>(wlen));
            MultiByteToWideChar(CP_UTF8, 0, src, srcLen, outText.data(), wlen);
            return true;
        }
    }

    wlen = MultiByteToWideChar(CP_ACP, 0, src, srcLen, nullptr, 0);
    if (wlen > 0) {
        outText.resize(static_cast<size_t>(wlen));
        MultiByteToWideChar(CP_ACP, 0, src, srcLen, outText.data(), wlen);
        return true;
    }
    return false;
}

bool LoadTheaterShortcutsFromIni(const std::wstring& iniPath, std::vector<TheaterShortcutItem>& outItems) {
    std::wstring content;
    if (!ReadIniFileUnicode(iniPath, content)) {
        return false;
    }

    bool inSection = false;
    bool foundSection = false;
    std::wstring sectionBody;
    size_t pos = 0;
    while (pos < content.size()) {
        size_t lineEnd = content.find_first_of(L"\r\n", pos);
        if (lineEnd == std::wstring::npos) {
            lineEnd = content.size();
        }
        std::wstring line = Trim(content.substr(pos, lineEnd - pos));
        pos = lineEnd + 1;

        if (line.size() >= 2 && line.front() == L'[' && line.back() == L']') {
            std::wstring secName = Trim(line.substr(1, line.size() - 2));
            inSection = (_wcsicmp(secName.c_str(), L"TheaterShortcuts") == 0);
            if (inSection) {
                foundSection = true;
            }
            continue;
        }
        if (inSection) {
            sectionBody.append(line);
            sectionBody.push_back(L'\n');
        }
    }

    if (!foundSection) {
        return false;
    }
    outItems.clear();
    ParseTheaterShortcutsText(sectionBody, outItems);
    return true;
}

} // namespace

Config LoadConfig() {
    Config cfg;
    InitDefaultBindings(cfg);
    InitDefaultTheaterShortcuts(cfg);

    std::wstring dir = GetThisModuleDir();
    std::wstring iniPath = dir.empty() ? L"vr_bf1.ini" : (dir + L"\\vr_bf1.ini");

    wchar_t targetBuf[1024] = {};
    GetPrivateProfileStringW(L"General", L"TargetProcess", L"bf1.exe", targetBuf, 1024, iniPath.c_str());
    cfg.targetProcesses = SplitCsv(targetBuf);
    if (cfg.targetProcesses.empty()) {
        cfg.targetProcesses.push_back(L"bf1.exe");
    }

    cfg.logLevel = ReadIniInt(iniPath, L"General", L"LogLevel", 2);
    cfg.logFrameInterval = ReadIniInt(iniPath, L"General", L"LogFrameInterval", 300);
    if (cfg.logFrameInterval < 1) {
        cfg.logFrameInterval = 300;
    }

    cfg.autoInit = ReadIniInt(iniPath, L"VR", L"AutoInit", 1) != 0;
    cfg.startInTheater = ReadIniInt(iniPath, L"VR", L"StartInTheater", 1) != 0;
    cfg.autoSwitchDeployMode = ReadIniInt(iniPath, L"VR", L"AutoSwitchDeployMode", 1) != 0;
    cfg.smoothDeployTransition = ReadIniInt(iniPath, L"VR", L"SmoothDeployTransition", 1) != 0;
    cfg.smoothDeathTransition = ReadIniInt(iniPath, L"VR", L"SmoothDeathTransition", 1) != 0;
    cfg.smoothReviveTransition = ReadIniInt(iniPath, L"VR", L"SmoothReviveTransition", 1) != 0;
    cfg.transitionDurationMs = ReadIniInt(iniPath, L"VR", L"TransitionDurationMs", 380);
    if (cfg.transitionDurationMs < 80) cfg.transitionDurationMs = 80;
    if (cfg.transitionDurationMs > 2000) cfg.transitionDurationMs = 2000;
    cfg.theaterDistance = ReadIniFloat(iniPath, L"VR", L"TheaterDistance", 2.5f);
    if (cfg.theaterDistance < 0.5f || cfg.theaterDistance > 20.0f) {
        cfg.theaterDistance = 2.5f;
    }
    cfg.theaterWidth = ReadIniFloat(iniPath, L"VR", L"TheaterWidth", 3.0f);
    if (cfg.theaterWidth < 0.5f || cfg.theaterWidth > 20.0f) {
        cfg.theaterWidth = 3.0f;
    }
    cfg.forceDesktopSyncInterval0 = ReadIniInt(iniPath, L"VR", L"ForceDesktopSyncInterval0", 1) != 0;

    cfg.keepWindowFocus = ReadIniInt(iniPath, L"Window", L"KeepWindowFocus", 1) != 0;

    cfg.toggleVRKey = ReadIniInt(iniPath, L"Hotkeys", L"ToggleVRKey", 0x78);
    cfg.toggleModeKey = ReadIniInt(iniPath, L"Hotkeys", L"ToggleModeKey", 0x77);
    cfg.recenterKey = ReadIniInt(iniPath, L"Hotkeys", L"RecenterKey", 0x76);
    cfg.toggle6DoFKey = ReadIniInt(iniPath, L"Hotkeys", L"Toggle6DoFKey", 0x75);
    cfg.ipdDecKey = ReadIniInt(iniPath, L"Hotkeys", L"IpdDecKey", 0x6D);
    cfg.ipdIncKey = ReadIniInt(iniPath, L"Hotkeys", L"IpdIncKey", 0x6B);
    cfg.safeUnloadModifier = ReadIniInt(iniPath, L"Hotkeys", L"SafeUnloadModifier", 0x11);

    cfg.enablePipe = ReadIniInt(iniPath, L"Research", L"EnablePipe", 1) != 0;

    cfg.enableCameraMonitor = ReadIniInt(iniPath, L"Camera", L"EnableCameraMonitor", 1) != 0;
    cfg.logCameraInterval = ReadIniInt(iniPath, L"Camera", L"LogCameraInterval", 120);
    if (cfg.logCameraInterval < 1) {
        cfg.logCameraInterval = 120;
    }

    cfg.ipd = ReadIniFloat(iniPath, L"Stereo", L"IPD", 0.064f);
    if (cfg.ipd < 0.020f || cfg.ipd > 0.120f) {
        cfg.ipd = 0.064f;
    }
    cfg.useDeviceIpd = ReadIniInt(iniPath, L"Stereo", L"UseDeviceIPD", 1) != 0;
    cfg.enable6DoFTranslation = ReadIniInt(iniPath, L"Stereo", L"Enable6DoFTranslation", 0) != 0;
    cfg.overrideFOV = ReadIniInt(iniPath, L"Stereo", L"OverrideFOV", 1) != 0;
    cfg.stereoFovDeg = ReadIniFloat(iniPath, L"Stereo", L"StereoFovDeg", 104.0f);
    if (cfg.stereoFovDeg < 60.0f || cfg.stereoFovDeg > 180.0f) {
        cfg.stereoFovDeg = 104.0f;
    }
    cfg.projectionFovScale = ReadIniFloat(iniPath, L"Stereo", L"ProjectionFovScale", 0.88f);
    if (cfg.projectionFovScale < 0.60f || cfg.projectionFovScale > 1.00f) {
        cfg.projectionFovScale = 0.88f;
    }
    cfg.poseQueueMaxDepth = ReadIniInt(iniPath, L"Stereo", L"PoseQueueMaxDepth", 2);
    if (cfg.poseQueueMaxDepth < 1 || cfg.poseQueueMaxDepth > 4) {
        cfg.poseQueueMaxDepth = 2;
    }
    cfg.enableControllerPointer = ReadIniInt(iniPath, L"Stereo", L"EnableControllerPointer", 1) != 0;
    cfg.showDesktopCursorInTheater = ReadIniInt(iniPath, L"Stereo", L"ShowDesktopCursorInTheater", 1) != 0;
    cfg.disableTaa = ReadIniInt(iniPath, L"Stereo", L"DisableTAA", 1) != 0;
    cfg.hudSafeArea = ReadIniFloat(iniPath, L"Stereo", L"HudSafeArea", 0.85f);
    if (cfg.hudSafeArea < 0.50f) {
        cfg.hudSafeArea = 0.50f;
    } else if (cfg.hudSafeArea > 1.00f) {
        cfg.hudSafeArea = 1.00f;
    }
    cfg.afrStereo = ReadIniInt(iniPath, L"Stereo", L"AfrStereo", 1) != 0;

    cfg.virtualRenderSize = ReadIniInt(iniPath, L"Performance", L"VirtualRenderSize", 1440);
    if (cfg.virtualRenderSize < 0 || cfg.virtualRenderSize > 8192) {
        cfg.virtualRenderSize = 1440;
    }
    cfg.interceptExclusiveFullscreen = ReadIniInt(iniPath, L"Performance", L"InterceptExclusiveFullscreen", 1) != 0;
    cfg.hideDesktopInVR = ReadIniInt(iniPath, L"Performance", L"HideDesktopInVR", 0) != 0;

    cfg.enableInfantryControls = ReadIniInt(iniPath, L"Controls", L"EnableInfantryControls", 1) != 0;
    cfg.enableHeadAim = ReadIniInt(iniPath, L"Controls", L"EnableHeadAim", 1) != 0;
    cfg.headAimGain = ReadIniFloat(iniPath, L"Controls", L"HeadAimGain", 140.0f);
    if (cfg.headAimGain < 20.0f || cfg.headAimGain > 1000.0f) {
        cfg.headAimGain = 140.0f;
    }
    cfg.snapTurn = ReadIniInt(iniPath, L"Controls", L"SnapTurn", 0) != 0;
    cfg.snapTurnAngleDeg = ReadIniFloat(iniPath, L"Controls", L"SnapTurnAngleDeg", 30.0f);
    if (cfg.snapTurnAngleDeg < 10.0f || cfg.snapTurnAngleDeg > 90.0f) {
        cfg.snapTurnAngleDeg = 30.0f;
    }
    cfg.snapTurnMouseDelta = ReadIniInt(iniPath, L"Controls", L"SnapTurnMouseDelta", 260);
    if (cfg.snapTurnMouseDelta < 20 || cfg.snapTurnMouseDelta > 2000) {
        cfg.snapTurnMouseDelta = 260;
    }
    cfg.smoothTurnSpeed = ReadIniFloat(iniPath, L"Controls", L"SmoothTurnSpeed", 900.0f);
    if (cfg.smoothTurnSpeed < 50.0f || cfg.smoothTurnSpeed > 5000.0f) {
        cfg.smoothTurnSpeed = 900.0f;
    }
    cfg.smoothTurnDegPerSec = ReadIniFloat(iniPath, L"Controls", L"SmoothTurnDegPerSec", 120.0f);
    if (cfg.smoothTurnDegPerSec < 15.0f || cfg.smoothTurnDegPerSec > 360.0f) {
        cfg.smoothTurnDegPerSec = 120.0f;
    }
    cfg.stickDeadzone = ReadIniFloat(iniPath, L"Controls", L"StickDeadzone", 0.25f);
    if (cfg.stickDeadzone < 0.05f || cfg.stickDeadzone > 0.80f) {
        cfg.stickDeadzone = 0.25f;
    }

    {
        wchar_t ptBuf[64] = {};
        GetPrivateProfileStringW(L"Controls", L"PanelToggleButton", L"LeftY", ptBuf, 64, iniPath.c_str());
        cfg.panelToggleButton = ParseInputSlot(ptBuf);
    }
    cfg.longPressMs = ReadIniInt(iniPath, L"Controls", L"LongPressMs", 400);
    if (cfg.longPressMs < 150) cfg.longPressMs = 150;
    if (cfg.longPressMs > 2000) cfg.longPressMs = 2000;

    // Stage B: [WeaponVR] 6DoF 控枪、双手持枪稳定、真实枪口弹道与 VR 铁瞄配置
    cfg.enable6DoFWeapon = ReadIniInt(iniPath, L"WeaponVR", L"Enable6DoFWeapon", 1) != 0;
    cfg.enableTwoHandGrip = ReadIniInt(iniPath, L"WeaponVR", L"EnableTwoHandGrip", 1) != 0;
    cfg.twoHandGripRadius = ReadIniFloat(iniPath, L"WeaponVR", L"TwoHandGripRadius", 0.45f);
    if (cfg.twoHandGripRadius < 0.15f || cfg.twoHandGripRadius > 0.80f) {
        cfg.twoHandGripRadius = 0.45f;
    }
    cfg.twoHandSmoothing = ReadIniFloat(iniPath, L"WeaponVR", L"TwoHandSmoothing", 0.35f);
    if (cfg.twoHandSmoothing < 0.0f) cfg.twoHandSmoothing = 0.0f;
    if (cfg.twoHandSmoothing > 0.85f) cfg.twoHandSmoothing = 0.85f;
    cfg.virtualStockStrength = ReadIniFloat(iniPath, L"WeaponVR", L"VirtualStockStrength", 0.40f);
    if (cfg.virtualStockStrength < 0.0f) cfg.virtualStockStrength = 0.0f;
    if (cfg.virtualStockStrength > 1.0f) cfg.virtualStockStrength = 1.0f;
    cfg.weaponPitchOffsetDeg = ReadIniFloat(iniPath, L"WeaponVR", L"WeaponPitchOffsetDeg", -15.0f);
    if (cfg.weaponPitchOffsetDeg < -60.0f || cfg.weaponPitchOffsetDeg > 60.0f) {
        cfg.weaponPitchOffsetDeg = -15.0f;
    }
    cfg.muzzleForwardOffset = ReadIniFloat(iniPath, L"WeaponVR", L"MuzzleForwardOffset", 0.55f);
    if (cfg.muzzleForwardOffset < 0.15f || cfg.muzzleForwardOffset > 1.20f) {
        cfg.muzzleForwardOffset = 0.55f;
    }
    cfg.vrNearPlane = ReadIniFloat(iniPath, L"WeaponVR", L"VrNearPlane", 0.03f);
    if (cfg.vrNearPlane < 0.015f) cfg.vrNearPlane = 0.015f;
    if (cfg.vrNearPlane > 0.08f) cfg.vrNearPlane = 0.08f;
    cfg.tightenTwoHandSpread = ReadIniInt(iniPath, L"WeaponVR", L"TightenTwoHandSpread", 1) != 0;
    cfg.twoHandSpreadBlend = ReadIniFloat(iniPath, L"WeaponVR", L"TwoHandSpreadBlend", 1.0f);
    if (cfg.twoHandSpreadBlend < 0.0f) cfg.twoHandSpreadBlend = 0.0f;
    if (cfg.twoHandSpreadBlend > 1.0f) cfg.twoHandSpreadBlend = 1.0f;
    cfg.suppressVanillaZoom = ReadIniInt(iniPath, L"WeaponVR", L"SuppressVanillaZoom", 1) != 0;

    for (const auto& def : kBindingDefs) {
        const size_t idx = static_cast<size_t>(def.slot);
        wchar_t buf[128] = {};
        GetPrivateProfileStringW(L"Bindings", def.keyName, def.defaultAction, buf, 128, iniPath.c_str());
        std::wstring raw(buf);
        const size_t pipePos = raw.find(L'|');
        if (pipePos != std::wstring::npos) {
            cfg.bindings[idx] = ParseBindAction(raw.substr(0, pipePos));
            std::wstring rhs = Trim(raw.substr(pipePos + 1));
            if (_wcsnicmp(rhs.c_str(), L"HOLD:", 5) == 0) {
                cfg.holdBindings[idx] = ParseBindAction(rhs);
            }
        } else {
            cfg.bindings[idx] = ParseBindAction(raw);
        }

        // Also support <Slot>_Hold=... (or HOLD:<Action>) in [Bindings] and [Controls] (Controls wins)
        std::wstring holdKey = std::wstring(def.keyName) + L"_Hold";
        wchar_t holdBuf[64] = {};
        if (GetPrivateProfileStringW(L"Bindings", holdKey.c_str(), L"", holdBuf, 64, iniPath.c_str()) > 0) {
            cfg.holdBindings[idx] = ParseBindAction(holdBuf);
        }
        if (GetPrivateProfileStringW(L"Controls", holdKey.c_str(), L"", holdBuf, 64, iniPath.c_str()) > 0) {
            cfg.holdBindings[idx] = ParseBindAction(holdBuf);
        }
    }

    // 加载巨幕左侧圆形快捷键列（若 INI 中未写 [TheaterShortcuts]，沿用默认 3 项）
    std::vector<TheaterShortcutItem> parsedShortcuts;
    if (LoadTheaterShortcutsFromIni(iniPath, parsedShortcuts) && !parsedShortcuts.empty()) {
        cfg.theaterShortcuts = std::move(parsedShortcuts);
    }

    return cfg;
}

bool SaveStereoConfig(const Config& cfg) {
    std::wstring dir = GetThisModuleDir();
    std::wstring iniPath = dir.empty() ? L"vr_bf1.ini" : (dir + L"\\vr_bf1.ini");

    wchar_t ipdBuf[32]{};
    wchar_t fovDegBuf[32]{};
    wchar_t fovScaleBuf[32]{};
    wchar_t safeAreaBuf[32]{};
    wchar_t distBuf[32]{};
    wchar_t widthBuf[32]{};
    wchar_t snapDegBuf[32]{};
    wchar_t smoothDegBuf[32]{};
    swprintf_s(ipdBuf, L"%.3f", cfg.ipd);
    swprintf_s(fovDegBuf, L"%.1f", cfg.stereoFovDeg);
    swprintf_s(fovScaleBuf, L"%.2f", cfg.projectionFovScale);
    swprintf_s(safeAreaBuf, L"%.2f", cfg.hudSafeArea);
    swprintf_s(distBuf, L"%.2f", cfg.theaterDistance);
    swprintf_s(widthBuf, L"%.2f", cfg.theaterWidth);
    swprintf_s(snapDegBuf, L"%.1f", cfg.snapTurnAngleDeg);
    swprintf_s(smoothDegBuf, L"%.1f", cfg.smoothTurnDegPerSec);

    BOOL ok = TRUE;
    ok &= WritePrivateProfileStringW(L"Stereo", L"IPD", ipdBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"UseDeviceIPD",
                                     cfg.useDeviceIpd ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"Enable6DoFTranslation",
                                     cfg.enable6DoFTranslation ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"StereoFovDeg", fovDegBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"ProjectionFovScale", fovScaleBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"DisableTAA",
                                     cfg.disableTaa ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"HudSafeArea", safeAreaBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Stereo", L"AfrStereo",
                                     cfg.afrStereo ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"VR", L"AutoSwitchDeployMode",
                                     cfg.autoSwitchDeployMode ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"VR", L"TheaterDistance", distBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"VR", L"TheaterWidth", widthBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Performance", L"HideDesktopInVR",
                                     cfg.hideDesktopInVR ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Controls", L"EnableHeadAim",
                                     cfg.enableHeadAim ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Controls", L"SnapTurn",
                                     cfg.snapTurn ? L"1" : L"0", iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Controls", L"SnapTurnAngleDeg", snapDegBuf, iniPath.c_str());
    ok &= WritePrivateProfileStringW(L"Controls", L"SmoothTurnDegPerSec", smoothDegBuf, iniPath.c_str());
    return ok != FALSE;
}

bool IsCurrentProcessTargeted(const Config& cfg) {
    wchar_t exePath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return false;
    }
    std::wstring full(exePath, len);
    size_t pos = full.find_last_of(L"\\/");
    std::wstring exeName = (pos == std::wstring::npos) ? full : full.substr(pos + 1);

    for (const auto& target : cfg.targetProcesses) {
        if (_wcsicmp(exeName.c_str(), target.c_str()) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace bf1vr
