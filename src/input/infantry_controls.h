#pragma once

#include "core/config.h"
#include <cstdint>

namespace bf1vr {

struct ControllerState {
    bool controllersActive = false;

    float leftStickX = 0.0f;
    float leftStickY = 0.0f;
    bool leftStickClick = false;
    float leftTrigger = 0.0f;
    float leftGrip = 0.0f;
    bool leftX = false;
    bool leftY = false;
    bool leftStickTouch = false;
    bool leftTriggerTouch = false;
    bool leftXTouch = false;
    bool leftYTouch = false;

    float rightStickX = 0.0f;
    float rightStickY = 0.0f;
    bool rightStickClick = false;
    float rightTrigger = 0.0f;
    float rightGrip = 0.0f;
    bool rightA = false;
    bool rightB = false;
    bool rightStickTouch = false;
    bool rightTriggerTouch = false;
    bool rightATouch = false;
    bool rightBTouch = false;

    // 右手 Aim 位姿（OpenXR LOCAL 空间，兼用于巨幕射线与 6DoF 控枪）
    bool aimPoseValid = false;
    float aimPos[3]{};
    float aimOri[4]{0.0f, 0.0f, 0.0f, 1.0f};

    // Stage B: 完整双手 6DoF 位姿（OpenXR LOCAL 空间，用于单手/双手持枪与虚拟抵肩）
    bool rightGripPoseValid = false;
    float rightGripPos[3]{};
    float rightGripOri[4]{0.0f, 0.0f, 0.0f, 1.0f};

    bool leftAimPoseValid = false;
    float leftAimPos[3]{};
    float leftAimOri[4]{0.0f, 0.0f, 0.0f, 1.0f};

    bool leftGripPoseValid = false;
    float leftGripPos[3]{};
    float leftGripOri[4]{0.0f, 0.0f, 0.0f, 1.0f};
};

class IInputSink {
public:
    virtual ~IInputSink() = default;
    virtual void SendKeyScan(uint16_t scanCode, bool down) = 0;
    virtual void SendMouseButton(bool rightButton, bool down) = 0;
    virtual void SendMouseMove(int dx, int dy) = 0;
};

struct ShortcutEvents {
    bool toggleMode = false;
    bool togglePanel = false;
    bool recenter = false;
    float headAimTurnRad = 0.0f;
};

class InfantryControls {
public:
    static InfantryControls& Instance();

    InfantryControls() = default;
    explicit InfantryControls(IInputSink* sinkOverride) : m_sinkOverride(sinkOverride) {}

    void SetHeadAimError(float errYawRad, float errPitchRad, bool valid);
    void ArmTriggerReleaseGate();
    /// 左手靠近护木或正在双手持枪时抑制 LeftGrip 原有按键转发（防止扶护木误扔手雷）
    void SetTwoHandGripSuppress(bool suppress) { m_twoHandGripSuppress = suppress; }

    /// Processes hand-free VR shortcuts (active in Theater & Projection when focused)
    /// and infantry gameplay controls (active ONLY in Projection + FOCUSED + EnableInfantryControls && !panelOpen).
    /// Calls ReleaseAll() immediately whenever gameplay controls become inactive.
    ShortcutEvents Update(
        const ControllerState& state,
        const Config& cfg,
        float dtSec,
        bool isProjection,
        bool isFocused,
        bool vrEnabled,
        bool panelOpen = false);

    void ReleaseAll();
    uint32_t GetHeldMask() const { return m_heldMask; }
    uint16_t GetActiveTapScanCode() const { return m_tapScanCode; }
    bool IsTriggerGateArmed() const { return m_waitTriggerRelease || m_triggerCooldownSec > 0.0f; }

private:
    void SetKeyBit(uint32_t bit, uint16_t scanCode, bool wantDown, IInputSink& sink);
    void SetMouseBit(uint32_t bit, int btn, bool wantDown, IInputSink& sink);
    void StartTap(uint16_t scanCode, IInputSink& sink);
    void UpdateTap(float dtSec, IInputSink& sink);
    void ReleaseSlot(size_t idx, IInputSink& sink);
    void ReleaseLongSlot(size_t idx, IInputSink& sink);

    IInputSink* m_sinkOverride = nullptr;
    uint32_t m_heldMask = 0; // WASD + binding slots
    BindAction m_slotActiveAction[static_cast<size_t>(VrInputSlot::Count)]{};
    bool m_slotHeld[static_cast<size_t>(VrInputSlot::Count)]{};
    bool m_slotPrevEdge[static_cast<size_t>(VrInputSlot::Count)]{};
    float m_slotHoldSec[static_cast<size_t>(VrInputSlot::Count)]{};
    bool m_slotWasDown[static_cast<size_t>(VrInputSlot::Count)]{};
    bool m_slotLongFired[static_cast<size_t>(VrInputSlot::Count)]{};
    bool m_slotLongHeld[static_cast<size_t>(VrInputSlot::Count)]{};
    BindAction m_slotLongAction[static_cast<size_t>(VrInputSlot::Count)]{};

    bool m_snapArmed = true;
    float m_panelHoldSec = 0.0f;
    bool m_panelLongFired = false;
    bool m_prevLeftGripY = false;
    bool m_prevBothSticks = false;
    bool m_theaterSpaceHeld = false;
    int m_weaponSlot = 0; // cycles 1(0x02) -> 2(0x03) -> 3(0x04) -> 4(0x05) -> 1
    uint16_t m_tapScanCode = 0;
    float m_tapRemainingSec = 0.0f;
    float m_smoothTurnAccum = 0.0f;

    bool m_waitTriggerRelease = false;
    float m_triggerCooldownSec = 0.0f;
    bool m_twoHandGripSuppress = false;

    bool m_headAimErrValid = false;
    float m_headAimErrYaw = 0.0f;
    float m_headAimErrPitch = 0.0f;
    bool m_headAimFilterInit = false;
    float m_filtErrYaw = 0.0f;
    float m_filtErrPitch = 0.0f;
    float m_prevFiltErrYaw = 0.0f;
    float m_prevFiltErrPitch = 0.0f;
};

} // namespace bf1vr
