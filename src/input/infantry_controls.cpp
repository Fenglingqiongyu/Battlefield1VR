#include "input/infantry_controls.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>

namespace bf1vr {

namespace {

enum HeldBit : uint32_t {
    kBitW    = 1u << 0,
    kBitS    = 1u << 1,
    kBitA    = 1u << 2,
    kBitD    = 1u << 3,
    kBitSlotBase = 1u << 4,
};

constexpr uint16_t kScanW = 0x11;
constexpr uint16_t kScanS = 0x1F;
constexpr uint16_t kScanA = 0x1E;
constexpr uint16_t kScanD = 0x20;
constexpr uint16_t kWeaponScans[4] = {0x02, 0x03, 0x04, 0x05}; // 1, 2, 3, 4

constexpr float kTapPulseSec = 0.080f;
constexpr float kDegToRad = 0.017453292519943295f;

class Win32InputSink final : public IInputSink {
public:
    void SendKeyScan(uint16_t scanCode, bool down) override {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = scanCode;
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0 : KEYEVENTF_KEYUP);
        SendInput(1, &in, sizeof(INPUT));
    }

    void SendMouseButton(bool rightButton, bool down) override {
        INPUT in{};
        in.type = INPUT_MOUSE;
        if (rightButton) {
            in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
        } else {
            in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
        }
        SendInput(1, &in, sizeof(INPUT));
    }

    void SendMouseMove(int dx, int dy) override {
        if (dx == 0 && dy == 0) {
            return;
        }
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dx = dx;
        in.mi.dy = dy;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &in, sizeof(INPUT));
    }
};

Win32InputSink g_win32Sink;

void SendMouseBtnByKind(IInputSink& sink, BindActionKind kind, bool down) {
    if (kind == BindActionKind::Lmb) {
        sink.SendMouseButton(false, down);
    } else if (kind == BindActionKind::Rmb) {
        sink.SendMouseButton(true, down);
    } else if (kind == BindActionKind::Mmb) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
        SendInput(1, &in, sizeof(INPUT));
    }
}

bool EvalSlotInput(const ControllerState& s, VrInputSlot slot, bool leftGripY) {
    switch (slot) {
    case VrInputSlot::LeftTrigger:       return s.leftTrigger > 0.55f;
    case VrInputSlot::LeftGrip:          return !s.leftY && (s.leftGrip > 0.60f);
    case VrInputSlot::LeftX:             return s.leftX;
    case VrInputSlot::LeftY:             return !leftGripY && s.leftY && (s.leftGrip <= 0.55f);
    case VrInputSlot::LeftStickClick:    return s.leftStickClick;
    case VrInputSlot::LeftStickTouch:    return s.leftStickTouch;
    case VrInputSlot::LeftTriggerTouch:  return s.leftTriggerTouch;
    case VrInputSlot::LeftXTouch:        return s.leftXTouch;
    case VrInputSlot::LeftYTouch:        return s.leftYTouch;
    case VrInputSlot::RightTrigger:      return s.rightTrigger > 0.55f;
    case VrInputSlot::RightGrip:         return s.rightGrip > 0.60f;
    case VrInputSlot::RightA:            return s.rightA;
    case VrInputSlot::RightB:            return s.rightB;
    case VrInputSlot::RightStickClick:   return s.rightStickClick;
    case VrInputSlot::RightStickTouch:   return s.rightStickTouch;
    case VrInputSlot::RightTriggerTouch: return s.rightTriggerTouch;
    case VrInputSlot::RightATouch:       return s.rightATouch;
    case VrInputSlot::RightBTouch:       return s.rightBTouch;
    default:                             return false;
    }
}

} // namespace

InfantryControls& InfantryControls::Instance() {
    static InfantryControls* instance = new InfantryControls();
    return *instance;
}

void InfantryControls::SetHeadAimError(float errYawRad, float errPitchRad, bool valid) {
    m_headAimErrYaw = errYawRad;
    m_headAimErrPitch = errPitchRad;
    m_headAimErrValid = valid;
}

void InfantryControls::ArmTriggerReleaseGate() {
    m_waitTriggerRelease = true;
    m_triggerCooldownSec = 0.15f;
}

void InfantryControls::SetKeyBit(uint32_t bit, uint16_t scanCode, bool wantDown, IInputSink& sink) {
    bool isDown = (m_heldMask & bit) != 0;
    if (wantDown && !isDown) {
        sink.SendKeyScan(scanCode, true);
        m_heldMask |= bit;
    } else if (!wantDown && isDown) {
        sink.SendKeyScan(scanCode, false);
        m_heldMask &= ~bit;
    }
}

void InfantryControls::SetMouseBit(uint32_t bit, int btn, bool wantDown, IInputSink& sink) {
    bool isDown = (m_heldMask & bit) != 0;
    if (wantDown && !isDown) {
        sink.SendMouseButton(btn != 0, true);
        m_heldMask |= bit;
    } else if (!wantDown && isDown) {
        sink.SendMouseButton(btn != 0, false);
        m_heldMask &= ~bit;
    }
}

void InfantryControls::StartTap(uint16_t scanCode, IInputSink& sink) {
    if (m_tapScanCode != 0) {
        sink.SendKeyScan(m_tapScanCode, false);
        m_tapScanCode = 0;
        m_tapRemainingSec = 0.0f;
    }
    sink.SendKeyScan(scanCode, true);
    m_tapScanCode = scanCode;
    m_tapRemainingSec = kTapPulseSec;
}

void InfantryControls::UpdateTap(float dtSec, IInputSink& sink) {
    if (m_tapScanCode == 0) {
        return;
    }
    m_tapRemainingSec -= dtSec;
    if (m_tapRemainingSec <= 0.0f) {
        sink.SendKeyScan(m_tapScanCode, false);
        m_tapScanCode = 0;
        m_tapRemainingSec = 0.0f;
    }
}

void InfantryControls::ReleaseSlot(size_t idx, IInputSink& sink) {
    if (!m_slotHeld[idx]) {
        return;
    }
    const BindAction& act = m_slotActiveAction[idx];
    if (act.kind == BindActionKind::KeyScan && act.scanCode != 0) {
        sink.SendKeyScan(act.scanCode, false);
    } else if (act.kind == BindActionKind::Lmb ||
               act.kind == BindActionKind::Rmb ||
               act.kind == BindActionKind::Mmb) {
        SendMouseBtnByKind(sink, act.kind, false);
    }
    m_slotHeld[idx] = false;
    m_slotActiveAction[idx] = {};
    m_heldMask &= ~(kBitSlotBase << idx);
}

void InfantryControls::ReleaseLongSlot(size_t idx, IInputSink& sink) {
    if (!m_slotLongHeld[idx]) {
        return;
    }
    const BindAction& act = m_slotLongAction[idx];
    if (act.kind == BindActionKind::KeyScan && act.scanCode != 0) {
        sink.SendKeyScan(act.scanCode, false);
    } else if (act.kind == BindActionKind::Lmb ||
               act.kind == BindActionKind::Rmb ||
               act.kind == BindActionKind::Mmb) {
        SendMouseBtnByKind(sink, act.kind, false);
    }
    m_slotLongHeld[idx] = false;
    m_slotLongAction[idx] = {};
}

void InfantryControls::ReleaseAll() {
    IInputSink& sink = m_sinkOverride ? *m_sinkOverride : g_win32Sink;

    if (m_tapScanCode != 0) {
        sink.SendKeyScan(m_tapScanCode, false);
        m_tapScanCode = 0;
        m_tapRemainingSec = 0.0f;
    }

    SetKeyBit(kBitW, kScanW, false, sink);
    SetKeyBit(kBitS, kScanS, false, sink);
    SetKeyBit(kBitA, kScanA, false, sink);
    SetKeyBit(kBitD, kScanD, false, sink);

    constexpr size_t kNumSlots = static_cast<size_t>(VrInputSlot::Count);
    for (size_t i = 0; i < kNumSlots; ++i) {
        ReleaseSlot(i, sink);
        ReleaseLongSlot(i, sink);
        m_slotPrevEdge[i] = false;
        m_slotHoldSec[i] = 0.0f;
        m_slotWasDown[i] = false;
        m_slotLongFired[i] = false;
    }

    if (m_theaterSpaceHeld) {
        sink.SendKeyScan(0x39, false);
        m_theaterSpaceHeld = false;
    }

    m_snapArmed = true;
    m_smoothTurnAccum = 0.0f;
    m_headAimFilterInit = false;
    m_filtErrYaw = 0.0f;
    m_filtErrPitch = 0.0f;
    m_prevFiltErrYaw = 0.0f;
    m_prevFiltErrPitch = 0.0f;
}

ShortcutEvents InfantryControls::Update(
    const ControllerState& state,
    const Config& cfg,
    float dtSec,
    bool isProjection,
    bool isFocused,
    bool vrEnabled,
    bool panelOpen) {
    ShortcutEvents ev{};

    const float longPressSec = static_cast<float>(std::max(150, std::min(2000, cfg.longPressMs))) * 0.001f;

    // Conflict-free VR combos (active in BOTH Theater & Projection when FOCUSED)
    bool leftGripY = false;
    if (vrEnabled && isFocused && state.controllersActive) {
        bool leftGripHeld = (state.leftGrip > 0.60f);
        leftGripY = leftGripHeld && state.leftY;
        if (leftGripY && !m_prevLeftGripY) {
            ev.toggleMode = true;
        }
        m_prevLeftGripY = leftGripY;

        if (cfg.panelToggleButton != VrInputSlot::Count) {
            const bool toggleDown = EvalSlotInput(state, cfg.panelToggleButton, leftGripY);
            if (toggleDown) {
                m_panelHoldSec += dtSec;
                if (!m_panelLongFired && m_panelHoldSec >= longPressSec) {
                    m_panelLongFired = true;
                    ev.togglePanel = true;
                }
            } else {
                m_panelHoldSec = 0.0f;
                m_panelLongFired = false;
            }
        } else {
            m_panelHoldSec = 0.0f;
            m_panelLongFired = false;
        }

        bool bothSticks = state.leftStickClick && state.rightStickClick;
        if (bothSticks && !m_prevBothSticks) {
            ev.recenter = true;
        }
        m_prevBothSticks = bothSticks;
    } else {
        m_panelHoldSec = 0.0f;
        m_panelLongFired = false;
        m_prevLeftGripY = false;
        m_prevBothSticks = false;
    }

    const bool gameplayActive = vrEnabled && isFocused && isProjection &&
                                !panelOpen && cfg.enableInfantryControls && state.controllersActive;
    if (!gameplayActive) {
        const bool wasTheaterSpace = m_theaterSpaceHeld;
        m_theaterSpaceHeld = false; // preserve across ReleaseAll below, manage explicitly
        ReleaseAll();
        m_theaterSpaceHeld = wasTheaterSpace;

        IInputSink& sink = m_sinkOverride ? *m_sinkOverride : g_win32Sink;
        const bool theaterJumpAllowed =
            vrEnabled && isFocused && !isProjection && !panelOpen && state.controllersActive;
        bool wantSpace = false;
        if (theaterJumpAllowed) {
            constexpr size_t kNumSlots = static_cast<size_t>(VrInputSlot::Count);
            for (size_t i = 0; i < kNumSlots; ++i) {
                const BindAction& act = cfg.bindings[i];
                if (act.kind == BindActionKind::KeyScan && act.scanCode == 0x39) {
                    if (EvalSlotInput(state, static_cast<VrInputSlot>(i), leftGripY)) {
                        wantSpace = true;
                        break;
                    }
                }
            }
        }
        if (wantSpace != m_theaterSpaceHeld) {
            sink.SendKeyScan(0x39, wantSpace);
            m_theaterSpaceHeld = wantSpace;
        }
        return ev;
    }

    if (m_theaterSpaceHeld) {
        IInputSink& sink = m_sinkOverride ? *m_sinkOverride : g_win32Sink;
        sink.SendKeyScan(0x39, false);
        m_theaterSpaceHeld = false;
    }

    // Trigger-Release Gate: prevent close-panel / deploy-transition accidental gunshot
    if (m_triggerCooldownSec > 0.0f) {
        m_triggerCooldownSec = std::max(0.0f, m_triggerCooldownSec - dtSec);
    }
    if (m_waitTriggerRelease) {
        if (state.rightTrigger < 0.20f) {
            m_waitTriggerRelease = false;
        }
    }
    const bool gateBlocking = m_waitTriggerRelease || (m_triggerCooldownSec > 0.0f);

    IInputSink& sink = m_sinkOverride ? *m_sinkOverride : g_win32Sink;
    UpdateTap(dtSec, sink);

    const float dz = cfg.stickDeadzone;

    // Left stick -> WASD
    SetKeyBit(kBitW, kScanW, state.leftStickY > dz, sink);
    SetKeyBit(kBitS, kScanS, state.leftStickY < -dz, sink);
    SetKeyBit(kBitD, kScanD, state.leftStickX > dz, sink);
    SetKeyBit(kBitA, kScanA, state.leftStickX < -dz, sink);

    // Dynamic [Bindings] execution for all 18 VR input slots
    constexpr size_t kNumSlots = static_cast<size_t>(VrInputSlot::Count);
    for (size_t i = 0; i < kNumSlots; ++i) {
        const auto slot = static_cast<VrInputSlot>(i);
        const BindAction& desired = cfg.bindings[i];

        // If binding changed while held, release old action first
        if (m_slotHeld[i] &&
            (m_slotActiveAction[i].kind != desired.kind ||
             m_slotActiveAction[i].scanCode != desired.scanCode)) {
            ReleaseSlot(i, sink);
        }

        bool rawDown = EvalSlotInput(state, slot, leftGripY);
        if (gateBlocking && (slot == VrInputSlot::RightTrigger || desired.kind == BindActionKind::Lmb)) {
            rawDown = false;
        }
        // Stage B v2: 仅在「6DoF 自由控枪模式 (!enableHeadAim)」下屏蔽原版右键 Zoom 与护木防误扔手雷；
        // 头瞄模式 (enableHeadAim=true) 下严格保持纯 Stage A 原版按键体验
        const bool free6DoFMode = (!cfg.enableHeadAim) && cfg.enable6DoFWeapon;
        if (free6DoFMode && cfg.suppressVanillaZoom && desired.kind == BindActionKind::Rmb) {
            rawDown = false;
        }
        if (free6DoFMode && cfg.enableTwoHandGrip && m_twoHandGripSuppress && slot == VrInputSlot::LeftGrip) {
            rawDown = false;
        }

        const BindAction& holdAct = cfg.holdBindings[i];
        const bool hasLongAction = (slot == cfg.panelToggleButton) || (holdAct.kind != BindActionKind::None);
        if (hasLongAction) {
            ReleaseSlot(i, sink);
            if (rawDown) {
                m_slotWasDown[i] = true;
                m_slotHoldSec[i] += dtSec;
                if (!m_slotLongFired[i] && m_slotHoldSec[i] >= longPressSec) {
                    m_slotLongFired[i] = true;
                    if (slot != cfg.panelToggleButton && holdAct.kind != BindActionKind::None) {
                        if (holdAct.kind == BindActionKind::WeaponCycle) {
                            m_weaponSlot = (m_weaponSlot + 1) % 4;
                            StartTap(kWeaponScans[m_weaponSlot], sink);
                        } else if (holdAct.kind == BindActionKind::KeyScan && holdAct.scanCode != 0) {
                            sink.SendKeyScan(holdAct.scanCode, true);
                            m_slotLongHeld[i] = true;
                            m_slotLongAction[i] = holdAct;
                        } else if (holdAct.kind == BindActionKind::Lmb ||
                                   holdAct.kind == BindActionKind::Rmb ||
                                   holdAct.kind == BindActionKind::Mmb) {
                            SendMouseBtnByKind(sink, holdAct.kind, true);
                            m_slotLongHeld[i] = true;
                            m_slotLongAction[i] = holdAct;
                        }
                    }
                }
            } else {
                if (m_slotLongHeld[i]) {
                    ReleaseLongSlot(i, sink);
                } else if (m_slotWasDown[i] && !m_slotLongFired[i]) {
                    if (desired.kind == BindActionKind::WeaponCycle) {
                        m_weaponSlot = (m_weaponSlot + 1) % 4;
                        StartTap(kWeaponScans[m_weaponSlot], sink);
                    } else if (desired.kind == BindActionKind::KeyScan && desired.scanCode != 0) {
                        StartTap(desired.scanCode, sink);
                    }
                }
                m_slotWasDown[i] = false;
                m_slotHoldSec[i] = 0.0f;
                m_slotLongFired[i] = false;
            }
            m_slotPrevEdge[i] = rawDown;
            continue;
        }

        if (desired.kind == BindActionKind::None) {
            ReleaseSlot(i, sink);
            m_slotPrevEdge[i] = rawDown;
            continue;
        }

        if (desired.kind == BindActionKind::WeaponCycle) {
            if (rawDown && !m_slotPrevEdge[i]) {
                m_weaponSlot = (m_weaponSlot + 1) % 4;
                StartTap(kWeaponScans[m_weaponSlot], sink);
            }
            m_slotPrevEdge[i] = rawDown;
            continue;
        }

        if (rawDown && !m_slotHeld[i]) {
            if (desired.kind == BindActionKind::KeyScan && desired.scanCode != 0) {
                sink.SendKeyScan(desired.scanCode, true);
                m_slotHeld[i] = true;
                m_slotActiveAction[i] = desired;
                m_heldMask |= (kBitSlotBase << i);
            } else if (desired.kind == BindActionKind::Lmb ||
                       desired.kind == BindActionKind::Rmb ||
                       desired.kind == BindActionKind::Mmb) {
                SendMouseBtnByKind(sink, desired.kind, true);
                m_slotHeld[i] = true;
                m_slotActiveAction[i] = desired;
                m_heldMask |= (kBitSlotBase << i);
            }
        } else if (!rawDown && m_slotHeld[i]) {
            ReleaseSlot(i, sink);
        }
        m_slotPrevEdge[i] = rawDown;
    }

    // Right stick X -> SnapTurn or SmoothTurn
    if (cfg.snapTurn) {
        if (m_snapArmed) {
            if (state.rightStickX > 0.65f) {
                if (cfg.enableHeadAim) {
                    ev.headAimTurnRad = -cfg.snapTurnAngleDeg * kDegToRad;
                } else {
                    sink.SendMouseMove(cfg.snapTurnMouseDelta, 0);
                }
                m_snapArmed = false;
            } else if (state.rightStickX < -0.65f) {
                if (cfg.enableHeadAim) {
                    ev.headAimTurnRad = cfg.snapTurnAngleDeg * kDegToRad;
                } else {
                    sink.SendMouseMove(-cfg.snapTurnMouseDelta, 0);
                }
                m_snapArmed = false;
            }
        } else if (std::fabs(state.rightStickX) < 0.30f) {
            if (m_theaterSpaceHeld) {
        sink.SendKeyScan(0x39, false);
        m_theaterSpaceHeld = false;
    }

    m_snapArmed = true;
        }
    } else {
        if (std::fabs(state.rightStickX) > dz && dtSec > 0.0f) {
            if (cfg.enableHeadAim) {
                ev.headAimTurnRad = -state.rightStickX * (cfg.smoothTurnDegPerSec * kDegToRad) * dtSec;
            } else {
                m_smoothTurnAccum += state.rightStickX * cfg.smoothTurnSpeed * dtSec;
                int dx = static_cast<int>(m_smoothTurnAccum);
                if (dx != 0) {
                    m_smoothTurnAccum -= static_cast<float>(dx);
                    sink.SendMouseMove(dx, 0);
                }
            }
        } else {
            m_smoothTurnAccum = 0.0f;
        }
    }

    // Damped, low-pass filtered, rate-limited Closed-Loop Head-Aim controller
    if (cfg.enableHeadAim && m_headAimErrValid) {
        const float dt = std::max(0.001f, std::min(0.05f, dtSec));
        constexpr float kTau = 0.08f;
        const float alpha = dt / (kTau + dt);

        if (!m_headAimFilterInit) {
            m_filtErrYaw = m_headAimErrYaw;
            m_filtErrPitch = m_headAimErrPitch;
            m_prevFiltErrYaw = m_filtErrYaw;
            m_prevFiltErrPitch = m_filtErrPitch;
            m_headAimFilterInit = true;
        } else {
            m_filtErrYaw += alpha * (m_headAimErrYaw - m_filtErrYaw);
            m_filtErrPitch += alpha * (m_headAimErrPitch - m_filtErrPitch);
        }

        const float dYaw = (m_filtErrYaw - m_prevFiltErrYaw) / dt;
        const float dPitch = (m_filtErrPitch - m_prevFiltErrPitch) / dt;
        m_prevFiltErrYaw = m_filtErrYaw;
        m_prevFiltErrPitch = m_filtErrPitch;

        constexpr float kDeadbandRad = 0.0015f;
        // Smoothly reduce proportional gain and increase derivative damping at lower FPS
        // (dt > 0.025s) so SendInput loop latency does not cause PD oscillation/wobble.
        const float slowT = std::max(0.0f, std::min(1.0f, (dt - 0.016f) / 0.024f));
        const float kpScale = 1.0f - 0.55f * slowT;
        const float kdEff = 0.03f + 0.04f * slowT;

        auto computeAxisDelta = [&](float err, float dErr) -> int {
            if (std::fabs(err) <= kDeadbandRad) {
                return 0;
            }
            const float u = -(kpScale * err + kdEff * dErr) * cfg.headAimGain;
            return std::max(-18, std::min(18, static_cast<int>(std::lround(u))));
        };

        const int dx = computeAxisDelta(m_filtErrYaw, dYaw);
        const int dy = computeAxisDelta(m_filtErrPitch, dPitch);
        if (dx != 0 || dy != 0) {
            sink.SendMouseMove(dx, dy);
        }
    } else {
        m_headAimFilterInit = false;
    }

    return ev;
}

} // namespace bf1vr
