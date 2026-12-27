#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bf1vr {

enum class BindActionKind : uint8_t {
    None = 0,
    KeyScan,
    Lmb,
    Rmb,
    Mmb,
    WeaponCycle,
};

struct BindAction {
    BindActionKind kind = BindActionKind::None;
    uint16_t scanCode = 0;
};

// 巨幕左侧圆形快捷键动作类型
enum class TheaterShortcutKind : uint8_t {
    Button = 0, // 普通点按：触发一次按下与抬起
    Switch = 1, // 切换保持：首次点击高亮并保持按下，再次点击或退出巨幕时自动释放
};

// 巨幕左侧单个圆形快捷键配置项（按键,类型,显示名称）
struct TheaterShortcutItem {
    uint16_t scanCode = 0;
    TheaterShortcutKind kind = TheaterShortcutKind::Button;
    std::wstring keyName;
    std::wstring label;
};

enum class VrInputSlot : size_t {
    LeftTrigger = 0,
    LeftGrip,
    LeftX,
    LeftY,
    LeftStickClick,
    LeftStickTouch,
    LeftTriggerTouch,
    LeftXTouch,
    LeftYTouch,
    RightTrigger,
    RightGrip,
    RightA,
    RightB,
    RightStickClick,
    RightStickTouch,
    RightTriggerTouch,
    RightATouch,
    RightBTouch,
    Count
};

struct Config {
    std::vector<std::wstring> targetProcesses;
    int logLevel = 2;
    int logFrameInterval = 300;

    bool autoInit = true;
    bool startInTheater = true;
    bool autoSwitchDeployMode = true;
    // 部署俯冲、死亡/倒地、医疗兵救援三类视角切换平滑过渡开关与时长
    bool smoothDeployTransition = true;
    bool smoothDeathTransition = true;
    bool smoothReviveTransition = true;
    int transitionDurationMs = 380;
    float theaterDistance = 2.5f;
    float theaterWidth = 3.0f;
    bool forceDesktopSyncInterval0 = true;

    bool keepWindowFocus = true;

    int toggleVRKey = 0x78;        // VK_F9
    int toggleModeKey = 0x77;      // VK_F8
    int recenterKey = 0x76;        // VK_F7
    int toggle6DoFKey = 0x75;      // VK_F6
    int ipdDecKey = 0x6D;          // VK_SUBTRACT
    int ipdIncKey = 0x6B;          // VK_ADD
    int safeUnloadModifier = 0x11; // VK_CONTROL

    bool enablePipe = true;

    bool enableCameraMonitor = true;
    int logCameraInterval = 120;

    float ipd = 0.064f;
    bool useDeviceIpd = true;
    bool enable6DoFTranslation = false;
    bool overrideFOV = true;
    float stereoFovDeg = 104.0f;
    float projectionFovScale = 0.88f;
    int poseQueueMaxDepth = 2;
    bool enableControllerPointer = true;
    bool showDesktopCursorInTheater = true;
    bool disableTaa = true;
    float hudSafeArea = 0.85f;
    bool afrStereo = true;

    int virtualRenderSize = 1440;
    bool interceptExclusiveFullscreen = true;
    bool hideDesktopInVR = false;

    bool enableInfantryControls = true;
    bool enableHeadAim = true;
    float headAimGain = 140.0f;
    bool snapTurn = false;
    float snapTurnAngleDeg = 30.0f;
    int snapTurnMouseDelta = 260;
    float smoothTurnSpeed = 900.0f;
    float smoothTurnDegPerSec = 120.0f;
    float stickDeadzone = 0.25f;
    VrInputSlot panelToggleButton = VrInputSlot::LeftY;
    int longPressMs = 400;

    // Stage B: 6DoF 控枪、双手持枪稳定、真实枪口弹道与 VR 铁瞄适配
    bool enable6DoFWeapon = true;          // 启用右手 6DoF 武器姿态驱动与真实枪口弹道
    bool enableTwoHandGrip = true;         // 左手靠近护木按 Grip 进入双手持枪稳定模式
    float twoHandGripRadius = 0.45f;       // 左手进入护木吸附半径（米）
    float twoHandSmoothing = 0.35f;        // 双手持枪平滑系数 [0..0.85]
    float virtualStockStrength = 0.40f;    // 虚拟抵肩防手抖权重 [0..1.0]
    float weaponPitchOffsetDeg = -15.0f;   // 右手柄枪管自然握持俯仰微调（度）
    float muzzleForwardOffset = 0.55f;     // 枪口沿枪管前伸距离（米）
    float vrNearPlane = 0.03f;             // VR 铁瞄近裁剪面（0.02..0.05 米）
    bool tightenTwoHandSpread = true;      // 双手持枪铁瞄时收紧底层腰射散布至机瞄精度
    float twoHandSpreadBlend = 1.0f;       // 腰射->机瞄散布收紧强度 [0..1.0]
    bool suppressVanillaZoom = true;       // VR 6DoF 控枪时屏蔽原版右键拉近屏幕 FOV 的 Zoom 动画

    BindAction bindings[static_cast<size_t>(VrInputSlot::Count)]{};
    BindAction holdBindings[static_cast<size_t>(VrInputSlot::Count)]{};
    std::vector<TheaterShortcutItem> theaterShortcuts;
};

BindAction ParseBindAction(const std::wstring& token);
VrInputSlot ParseInputSlot(const std::wstring& token);
void InitDefaultBindings(Config& cfg);
void InitDefaultTheaterShortcuts(Config& cfg);
void ParseTheaterShortcutsText(const std::wstring& text, std::vector<TheaterShortcutItem>& outItems);
Config LoadConfig();
bool SaveStereoConfig(const Config& cfg);
bool IsCurrentProcessTargeted(const Config& cfg);

} // namespace bf1vr
