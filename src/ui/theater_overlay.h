#pragma once

#include "core/config.h"

#include <Windows.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bf1vr {

/// 发送 Win32 硬件扫描码键盘事件（支持扩展键 0xE0xx），零焦点抢占
void SendHardwareKeyScan(uint16_t scanCode, bool down);

/// 发送一次完整的硬件扫描码敲击（支持自动叠加/释放左 Shift）
void SendHardwareKeyTap(uint16_t scanCode, bool withShift);

/// 虚拟键盘点击结果类型
enum class KeyboardHitKind : uint8_t {
    None = 0,
    DragBar,    // 顶部拖拽把手条（按住即可在 3D 空间拖动键盘位置）
    ResetPos,   // 重置键盘位置按钮
    CloseKbd,   // 收起键盘按钮
    Key,        // 普通键盘按键
};

struct VirtualKeyDef {
    RECT rect{};
    uint16_t scanCode = 0;
    const wchar_t* normalLabel = L"";
    const wchar_t* shiftedLabel = L"";
    bool isShift = false;
    bool isCaps = false;
    bool isLetter = false;
};

/// 巨幕交互 UI：包含左侧独立悬浮圆形快捷键列（128x640）与可收起可拖拽英文虚拟键盘（512x208）。
/// 两个图层均严格遵循 SteamVR XrCompositionLayerQuad 的 LOD <= 0 安全分辨率预算并采用预乘 Alpha，
/// 彻底避免大距离或偏头斜视时触发未初始化 Mip 导致的 VR 黑边/黑化。
class TheaterOverlayUI {
public:
    // 左侧圆形快捷键列纹理尺寸（128x640，配合等比物理尺寸在 0.80m..3.50m 全程满足 LOD <= -0.45）
    static constexpr int kDockWidth = 128;
    static constexpr int kDockHeight = 640;

    // 悬浮虚拟键盘纹理尺寸（512x208，在 0.65m..3.50m 及 22° 仰角+50° 偏头下全程满足 LOD <= -0.40）
    static constexpr int kKbdWidth = 512;
    static constexpr int kKbdHeight = 208;

    using KeySendFn = std::function<void(uint16_t scanCode, bool down)>;

    TheaterOverlayUI() = default;
    ~TheaterOverlayUI();

    TheaterOverlayUI(const TheaterOverlayUI&) = delete;
    TheaterOverlayUI& operator=(const TheaterOverlayUI&) = delete;

    bool Init(const std::vector<TheaterShortcutItem>& shortcuts);
    void Shutdown();

    /// 重新加载左侧快捷键列表（切换前自动释放所有已激活的 switch 键）
    void SetShortcuts(const std::vector<TheaterShortcutItem>& shortcuts, const KeySendFn& sendFn = nullptr);

    // ---- 左侧圆形快捷键列交互 ----
    void SetDockHoverUV(bool visible, float u, float v);
    /// 射线指向左侧圆钮列时，用右手摇杆 Y 轴滚动自定义快捷键列表（上推向上滚、下推向下滚）
    void ScrollDockByStick(float stickY, float deadzone, float dtSec);
    /// 点击左侧圆钮列；返回 true 表示点击了某圆形按钮（含固定「键盘」按钮）
    bool ClickDockUV(float u, float v, const KeySendFn& sendFn = nullptr);
    /// 释放所有处于按住高亮状态的 switch 快捷键与未到期的点按队列（退出巨幕、开设置面板、失焦或卸载时调用防卡键）
    void ReleaseAllSwitches(const KeySendFn& sendFn = nullptr);
    /// 每帧推进 85ms 点按保持队列，到期自动发送 KeyUp（确保寒霜引擎轮询能捕获 ESC/J 等单次点按）
    void UpdateTimedTaps(float dtSec, const KeySendFn& sendFn = nullptr);
    bool HasActiveSwitch() const;
    bool IsShortcutSwitchActive(size_t index) const;
    float GetDockScrollOffset() const { return m_dockScrollPx; }
    float GetDockMaxScroll() const;

    // ---- 虚拟键盘状态与交互 ----
    bool IsKeyboardOpen() const { return m_kbdOpen; }
    void SetKeyboardOpen(bool open);
    bool ToggleKeyboard();
    void SetKeyboardHoverUV(bool visible, float u, float v);
    void SetKeyboardDragging(bool dragging);
    bool IsKeyboardDragging() const { return m_kbdDragging; }
    /// 命中测试虚拟键盘区域（拖拽条、重置、收起或具体键帽索引）
    KeyboardHitKind HitTestKeyboardUV(float u, float v, int& outKeyIndex) const;
    /// 触发键盘按键点击（内部自动处理单次 Shift、CapsLock 与纯硬件扫描码发送）
    KeyboardHitKind ClickKeyboardUV(float u, float v, const KeySendFn& sendFn = nullptr);
    bool IsShiftActive() const { return m_shiftActive; }
    bool IsCapsActive() const { return m_capsActive; }

    // ---- 脏标记重绘与像素输出（预乘 BGRA32）----
    bool RenderDockIfDirty();
    bool RenderKeyboardIfDirty();
    const uint32_t* GetDockPixelsBGRA() const { return m_dockPixels; }
    const uint32_t* GetKeyboardPixelsBGRA() const { return m_kbdPixels; }

private:
    struct ShortcutState {
        TheaterShortcutItem item;
        bool active = false; // switch 类型当前是否处于按下高亮态
    };

    struct PendingKeyTap {
        uint16_t scanCode = 0;
        bool withShift = false;
        float remainingSec = 0.0f;
    };

    void EnqueueTimedTap(uint16_t scanCode, bool withShift, const KeySendFn& sendFn);
    void BuildKeyboardLayout();
    void DrawDock();
    void DrawKeyboard();
    /// 命中左侧圆钮列：-1=未命中，-2=底部固定「键盘」圆钮，>=0=自定义快捷键索引
    int HitTestDockUV(float u, float v) const;

    std::vector<ShortcutState> m_shortcuts;
    std::vector<PendingKeyTap> m_pendingTaps;
    float m_dockScrollPx = 0.0f;
    int m_dockHoverIdx = -1; // -1=无, -2=键盘圆钮, >=0=自定义项
    bool m_dockDirty = true;

    bool m_kbdOpen = false;
    bool m_kbdDragging = false;
    bool m_shiftActive = false; // 单次粘滞 Shift：输入 1 个大写字母或上档符号后自动回落
    bool m_capsActive = false;  // CapsLock 常亮大写状态
    KeyboardHitKind m_kbdHoverKind = KeyboardHitKind::None;
    int m_kbdHoverKey = -1;
    bool m_kbdDirty = true;

    RECT m_kbdDragRect{};
    RECT m_kbdResetRect{};
    RECT m_kbdCloseRect{};
    std::vector<VirtualKeyDef> m_keys;

    // 左侧圆钮列 GDI DIB 资源
    HDC m_dockDc = nullptr;
    HBITMAP m_dockDib = nullptr;
    HBITMAP m_dockOldBmp = nullptr;
    uint32_t* m_dockPixels = nullptr;

    // 虚拟键盘 GDI DIB 资源
    HDC m_kbdDc = nullptr;
    HBITMAP m_kbdDib = nullptr;
    HBITMAP m_kbdOldBmp = nullptr;
    uint32_t* m_kbdPixels = nullptr;

    // 共享自适应字号字体缓存（大->小用于圆钮文字自适应缩放与键盘键帽）
    HFONT m_fonts[5]{};
    HFONT m_kbdKeyFont = nullptr;
    HFONT m_kbdSmallFont = nullptr;
};

} // namespace bf1vr
