#include "input/infantry_controls.h"
#include "game/bf1_camera.h"
#include "game/bf1_weapon_vr.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace bf1vr;

namespace {

struct RecordedEvent {
    enum Kind { Key, MouseBtn, MouseMove } kind;
    uint16_t scan = 0;
    bool down = false;
    int dx = 0;
    int dy = 0;
};

class MockInputSink final : public IInputSink {
public:
    std::vector<RecordedEvent> events;

    void SendKeyScan(uint16_t scanCode, bool down) override {
        events.push_back({RecordedEvent::Key, scanCode, down, 0, 0});
    }
    void SendMouseButton(bool rightButton, bool down) override {
        events.push_back({RecordedEvent::MouseBtn, 0, down, rightButton ? 1 : 0, 0});
    }
    void SendMouseMove(int dx, int dy) override {
        events.push_back({RecordedEvent::MouseMove, 0, false, dx, dy});
    }
};

} // namespace

int main() {
    MockInputSink sink;
    InfantryControls ctrl(&sink);
    Config cfg{};
    InitDefaultBindings(cfg);
    cfg.enableInfantryControls = true;
    cfg.enableHeadAim = false;
    cfg.snapTurn = true;
    cfg.snapTurnMouseDelta = 260;
    cfg.smoothTurnSpeed = 900.0f;
    cfg.stickDeadzone = 0.25f;

    // 1. Deadzone
    {
        ControllerState s{};
        s.controllersActive = true;
        s.leftStickX = 0.20f;
        s.leftStickY = -0.20f;
        ctrl.Update(s, cfg, 0.016f, true, true, true);
        if (!sink.events.empty() || ctrl.GetHeldMask() != 0) {
            std::printf("FAIL: deadzone emitted events\n");
            return 1;
        }
    }

    // 2. 80ms timed hold for 1 -> 2 -> 3 -> 4 -> 1 weapon swap
    {
        uint16_t expectedScans[5] = {0x03, 0x04, 0x05, 0x02, 0x03};
        for (int step = 0; step < 5; ++step) {
            sink.events.clear();
            ControllerState s{};
            s.controllersActive = true;
            s.leftY = true;
            ctrl.Update(s, cfg, 0.016f, true, true, true);
            // Release before LongPressMs triggers 80ms tap
            s.leftY = false;
            ctrl.Update(s, cfg, 0.016f, true, true, true);
            bool sawDown = false;
            bool sawUpImmediately = false;
            for (const auto& e : sink.events) {
                if (e.kind == RecordedEvent::Key && e.scan == expectedScans[step] && e.down) sawDown = true;
                if (e.kind == RecordedEvent::Key && e.scan == expectedScans[step] && !e.down) sawUpImmediately = true;
            }
            if (!sawDown || sawUpImmediately) {
                std::printf("FAIL: 80ms tap step %d\n", step);
                return 2;
            }
            sink.events.clear();
            ctrl.Update(s, cfg, 0.090f, true, true, true);
            bool sawUp = false;
            for (const auto& e : sink.events) {
                if (e.kind == RecordedEvent::Key && e.scan == expectedScans[step] && !e.down) sawUp = true;
            }
            if (!sawUp) {
                std::printf("FAIL: 80ms tap did not release after 90ms\n");
                return 3;
            }
        }
    }

    // 3. Custom [Bindings] + capacitive touch + ReleaseAll()
    {
        cfg.bindings[static_cast<size_t>(VrInputSlot::RightATouch)] = ParseBindAction(L"Q");
        if (cfg.bindings[static_cast<size_t>(VrInputSlot::RightATouch)].kind != BindActionKind::KeyScan) {
            std::printf("FAIL: ParseBindAction(Q) failed\n");
            return 4;
        }

        sink.events.clear();
        ControllerState s{};
        s.controllersActive = true;
        s.rightATouch = true;
        ctrl.Update(s, cfg, 0.016f, true, true, true);
        if (ctrl.GetHeldMask() == 0) {
            std::printf("FAIL: RightATouch=Q did not hold\n");
            return 5;
        }
        ctrl.ReleaseAll();
        if (ctrl.GetHeldMask() != 0) {
            std::printf("FAIL: ReleaseAll did not clear RightATouch=Q\n");
            return 6;
        }
    }

    // 4. Trigger-Release Gate (blocks LMB until rightTrigger < 0.20f and 0.15s cooldown)
    {
        sink.events.clear();
        ctrl.ArmTriggerReleaseGate();
        ControllerState s{};
        s.controllersActive = true;
        s.rightTrigger = 0.90f; // still held from closing panel!
        ctrl.Update(s, cfg, 0.20f, true, true, true);
        for (const auto& e : sink.events) {
            if (e.kind == RecordedEvent::MouseBtn && e.dx == 0 && e.down) {
                std::printf("FAIL: Trigger-Release Gate allowed LMB while trigger held\n");
                return 7;
            }
        }
        // Release trigger, then press again -> should fire LMB
        s.rightTrigger = 0.0f;
        ctrl.Update(s, cfg, 0.016f, true, true, true);
        sink.events.clear();
        s.rightTrigger = 0.90f;
        ctrl.Update(s, cfg, 0.016f, true, true, true);
        bool sawLmb = false;
        for (const auto& e : sink.events) {
            if (e.kind == RecordedEvent::MouseBtn && e.dx == 0 && e.down) sawLmb = true;
        }
        if (!sawLmb) {
            std::printf("FAIL: LMB did not fire after Trigger-Release Gate cleared\n");
            return 8;
        }
        ctrl.ReleaseAll();
    }

    // 5. Phase 5B default bindings check (LeftGrip=G, LeftX=R, RightA=SPACE, RightB=R, RightStickClick=F)
    {
        if (cfg.bindings[static_cast<size_t>(VrInputSlot::LeftGrip)].scanCode != 0x22 ||
            cfg.bindings[static_cast<size_t>(VrInputSlot::LeftX)].scanCode != 0x13 ||
            cfg.bindings[static_cast<size_t>(VrInputSlot::RightA)].scanCode != 0x39 ||
            cfg.bindings[static_cast<size_t>(VrInputSlot::RightB)].scanCode != 0x13 ||
            cfg.bindings[static_cast<size_t>(VrInputSlot::RightStickClick)].scanCode != 0x21) {
            std::printf("FAIL: Phase 5B default bindings mismatch\n");
            return 9;
        }
    }

    // 5b. Strict long-press LeftY (>= LongPressMs) toggles panel; short-press (< LongPressMs) does NOT toggle panel and fires WEAPON_CYCLE on release
    {
        sink.events.clear();
        ControllerState s{};
        s.controllersActive = true;
        s.leftY = true;
        // Short hold (100ms < 400ms): must NOT toggle panel and must NOT fire weapon cycle yet
        ShortcutEvents ev = ctrl.Update(s, cfg, 0.10f, true, true, true);
        if (ev.togglePanel) {
            std::printf("FAIL: Short-press LeftY toggled panel prematurely\n");
            return 18;
        }
        for (const auto& e : sink.events) {
            if (e.kind == RecordedEvent::Key) {
                std::printf("FAIL: Short-press LeftY fired key before release\n");
                return 19;
            }
        }
        // Release before 400ms -> fires WEAPON_CYCLE tap on release, still no panel toggle
        s.leftY = false;
        ev = ctrl.Update(s, cfg, 0.016f, true, true, true);
        if (ev.togglePanel) {
            std::printf("FAIL: Releasing short-press LeftY toggled panel\n");
            return 20;
        }
        bool sawWeaponTap = false;
        for (const auto& e : sink.events) {
            if (e.kind == RecordedEvent::Key && e.scan == 0x04 && e.down) sawWeaponTap = true;
        }
        if (!sawWeaponTap) {
            std::printf("FAIL: Short-press LeftY did not fire WEAPON_CYCLE on release\n");
            return 21;
        }

        // Finish short-press tap pulse before testing long-press
        ctrl.Update(s, cfg, 0.090f, true, true, true);

        // Long hold (2x 220ms = 440ms >= 400ms): toggles panel and suppresses WEAPON_CYCLE and G(0x22)
        sink.events.clear();
        s.leftY = true;
        ev = ctrl.Update(s, cfg, 0.22f, true, true, true);
        if (ev.togglePanel) {
            std::printf("FAIL: LeftY toggled panel at 220ms (< 400ms)\n");
            return 22;
        }
        ev = ctrl.Update(s, cfg, 0.22f, true, true, true);
        if (!ev.togglePanel) {
            std::printf("FAIL: Long-press LeftY (>= 400ms) did not toggle panel\n");
            return 23;
        }
        s.leftY = false;
        ctrl.Update(s, cfg, 0.016f, true, true, true);
        for (const auto& e : sink.events) {
            if (e.kind == RecordedEvent::Key && (e.scan == 0x05 || e.scan == 0x22)) {
                std::printf("FAIL: Long-press LeftY leaked weapon cycle or grenade key\n");
                return 24;
            }
        }

        // In Theater mode (!isProjection, !panelOpen), RightA should still forward SPACE (0x39)
        sink.events.clear();
        s = {};
        s.controllersActive = true;
        s.rightA = true;
        ctrl.Update(s, cfg, 0.016f, false, true, true, false);
        bool sawSpaceDown = false;
        for (const auto& e : sink.events) {
            if (e.kind == RecordedEvent::Key && e.scan == 0x39 && e.down) sawSpaceDown = true;
        }
        if (!sawSpaceDown) {
            std::printf("FAIL: RightA SPACE did not forward in Theater mode\n");
            return 25;
        }
        ctrl.ReleaseAll();
    }

    // 6. DeployModeStateMachine (server-join guard, main menu reset, outdoor & indoor deploy -> respawn, death < 56 deg -> KillCam lock, skip-death)
    {
        DeployModeStateMachine sm;
        Vec3 origin{0.0f, 1.0f, 0.0f};
        Vec3 overviewPos{100.0f, 220.0f, 100.0f};
        Vec3 worldPos{228.0f, 65.0f, 135.0f};

        // (a) Server-join intro (far=45000.1, fovY=28.89 AND far=45000.1, fovY=75.0 before Deploy Overview)
        // must NEVER switch to Projection!
        for (int i = 0; i < 10; ++i) {
            if (sm.Update(true, true, 45000.1f, 28.89f, 5.0f, worldPos, false, 0.10f) ==
                DeployModeAction::SwitchToProjection) {
                std::printf("FAIL: server-join intro (fovY=28.89) switched to Projection\n");
                return 10;
            }
        }
        for (int i = 0; i < 20; ++i) {
            if (sm.SawDeployOverview() ||
                sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.10f) ==
                    DeployModeAction::SwitchToProjection) {
                std::printf("FAIL: server-join intro (fovY=75.0 pre-overview) switched to Projection\n");
                return 10;
            }
        }

        // Outdoor Deploy Overview (>= 0.20s sets m_sawDeployOverview)
        sm.Update(true, true, 45000.1f, 55.0f, 45.0f, overviewPos, false, 0.15f);
        sm.Update(true, true, 45000.1f, 55.0f, 45.0f, overviewPos, false, 0.15f);
        if (!sm.SawDeployOverview()) {
            std::printf("FAIL: SawDeployOverview not set on outdoor overview\n");
            return 11;
        }

        // (b) Main Menu (far=20000.1, fovY=20.0) resets m_sawDeployOverview = false!
        sm.Update(true, true, 20000.1f, 20.0f, 0.0f, worldPos, false, 0.10f);
        if (sm.SawDeployOverview()) {
            std::printf("FAIL: Main Menu (far=20000.1, fovY=20.0) did not reset SawDeployOverview\n");
            return 11;
        }
        // Confirm still blocked from Projection after Main Menu reset
        for (int i = 0; i < 10; ++i) {
            if (sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.10f) ==
                DeployModeAction::SwitchToProjection) {
                std::printf("FAIL: Switched to Projection after Main Menu reset without Deploy Overview\n");
                return 11;
            }
        }

        // (c1) Outdoor Deploy Overview (far=45000.1, fovY=55, pitch=45) -> Respawn swoop land -> SwitchToProjection
        sm.Update(true, true, 45000.1f, 55.0f, 45.0f, overviewPos, false, 0.15f);
        sm.Update(true, true, 45000.1f, 55.0f, 45.0f, overviewPos, false, 0.15f);
        if (!sm.SawDeployOverview()) {
            std::printf("FAIL: Outdoor Deploy Overview did not arm SawDeployOverview\n");
            return 12;
        }
        sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.15f); // arrival frame (high speed)
        if (sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.16f) !=
            DeployModeAction::SwitchToProjection) {
            std::printf("FAIL: Outdoor Deploy swoop land did not switch to Projection\n");
            return 12;
        }

        // Holding ADS (isHoldingAds=true) with zoomed FOV < 56 must NOT trigger death switch
        for (int i = 0; i < 5; ++i) {
            if (sm.Update(true, true, 45000.1f, 42.0f, 35.0f, worldPos, true, 0.10f) ==
                DeployModeAction::SwitchToTheater) {
                std::printf("FAIL: ADS zoom falsely triggered death SwitchToTheater\n");
                return 12;
            }
        }

        // Death (fovY = 54.0 < 56.0 for >= 0.20s with !isHoldingAds) -> SwitchToTheater
        sm.Update(true, true, 45000.1f, 54.0f, 0.0f, worldPos, false, 0.12f);
        if (sm.Update(true, true, 45000.1f, 54.0f, 0.0f, worldPos, false, 0.12f) !=
            DeployModeAction::SwitchToTheater) {
            std::printf("FAIL: Death (fovY=54 < 56) did not switch to Theater\n");
            return 13;
        }

        // After death, 5s KillCam (fovY=75) at worldPos must stay locked in Theater without bouncing back
        for (int k = 0; k < 20; ++k) {
            if (sm.SawDeployOverview() ||
                sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.25f) ==
                    DeployModeAction::SwitchToProjection) {
                std::printf("FAIL: Death KillCam bounced back to Projection without Deploy Overview\n");
                return 13;
            }
        }

        // (c2) Indoor / close-farPlane Deploy Overview (far=20000.1, fovY=55) -> Respawn swoop land -> SwitchToProjection
        sm.Update(true, true, 20000.1f, 55.0f, 0.0f, worldPos, false, 0.12f);
        sm.Update(true, true, 20000.1f, 55.0f, 0.0f, worldPos, false, 0.12f);
        if (!sm.SawDeployOverview()) {
            std::printf("FAIL: Indoor Deploy Overview (far=20000.1, fovY=55) did not set SawDeployOverview\n");
            return 14;
        }
        if (sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.16f) !=
            DeployModeAction::SwitchToProjection) {
            std::printf("FAIL: Indoor Deploy Overview -> Respawn did not switch to Projection\n");
            return 14;
        }

        // Test Skip-Death sky swoop (vel > 28, vy > 12) -> SwitchToTheater + locks KillCam
        Vec3 skyPos{worldPos.x, worldPos.y + 5.0f, worldPos.z}; // +5m in 0.1s = 50 m/s upward
        if (sm.Update(true, true, 45000.1f, 75.0f, 20.0f, skyPos, false, 0.10f) !=
            DeployModeAction::SwitchToTheater) {
            std::printf("FAIL: Skip-death sky swoop did not switch to Theater\n");
            return 15;
        }
        if (sm.SawDeployOverview()) {
            std::printf("FAIL: Skip-death sky swoop did not clear SawDeployOverview\n");
            return 15;
        }

        // Manual toggle in menu (fovY=20 < 35) or deploy overview must NOT suppress SwitchToProjection when deploying
        sm.NotifyManualModeSwitch();
        sm.Update(true, true, 20000.1f, 20.0f, 0.0f, worldPos, false, 0.25f); // menu clears override
        sm.Update(true, true, 20000.1f, 55.0f, 0.0f, worldPos, false, 0.25f); // indoor deploy overview
        if (sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.16f) !=
            DeployModeAction::SwitchToProjection) {
            std::printf("FAIL: Manual toggle in menu suppressed SwitchToProjection after overview\n");
            return 16;
        }

        sm.Update(true, true, 45000.1f, 48.0f, 0.0f, worldPos, false, 0.25f); // death (< 56) -> MenuOrDeploy
        sm.Update(true, true, 45000.1f, 55.0f, 45.0f, overviewPos, false, 0.25f); // outdoor overview
        sm.NotifyManualModeSwitch(); // manual toggle while in overview
        sm.Update(true, true, 45000.1f, 55.0f, 45.0f, overviewPos, false, 0.05f); // cleared by held overview
        sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.15f); // arrival frame
        if (sm.Update(true, true, 45000.1f, 75.0f, 0.0f, worldPos, false, 0.16f) !=
            DeployModeAction::SwitchToProjection) {
            std::printf("FAIL: Manual toggle in deploy overview suppressed SwitchToProjection\n");
            return 17;
        }
        (void)origin;
    }

    // 7. Stage A: 真实玩家状态机（非亚眠地图、高速飞机/坦克载具、倒地待救 -> 医疗兵救起、手动巨幕锁定）
    {
        DeployModeStateMachine sm;
        DeployTransitionReason reason = DeployTransitionReason::None;
        PlayerRealState ps{};
        ps.valid = true;

        // (a) 主菜单/未部署态保持巨幕
        ps.lifeState = PlayerLifeState::MenuOrUnspawned;
        if (sm.UpdateFromPlayerState(true, ps, true, {0.0f, 1.0f, 0.0f}, 0.25f, reason) != DeployModeAction::None) {
            std::printf("FAIL: initial unspawned state should not trigger transition\n");
            return 30;
        }

        // (b) 高海拔非亚眠地图步兵部署（pos.y=350m）：俯冲高速阶段等待，落地后切 3D (Deploy)
        ps.lifeState = PlayerLifeState::AliveInfantry;
        ps.entityPtr = 0x11110000ULL;
        ps.soldierPtr = 0x11110000ULL;
        ps.health = 100.0f;
        sm.UpdateFromPlayerState(true, ps, true, {10.0f, 450.0f, 10.0f}, 0.10f, reason);
        if (sm.UpdateFromPlayerState(true, ps, true, {10.0f, 350.0f, 10.0f}, 0.10f, reason) != DeployModeAction::None) {
            std::printf("FAIL: high-speed deploy swoop switched too early\n");
            return 31;
        }
        if (sm.UpdateFromPlayerState(true, ps, true, {10.0f, 350.2f, 10.0f}, 0.15f, reason) !=
                DeployModeAction::SwitchToProjection ||
            reason != DeployTransitionReason::Deploy) {
            std::printf("FAIL: infantry deploy land did not trigger Deploy SwitchToProjection\n");
            return 32;
        }

        // (c) 倒地待救 (ManDown) -> 切巨幕，随后同一士兵被医疗兵救起 -> 切 3D (Revive)
        ps.lifeState = PlayerLifeState::ManDown;
        ps.health = 0.0f;
        if (sm.UpdateFromPlayerState(true, ps, true, {10.0f, 350.2f, 10.0f}, 0.06f, reason) !=
                DeployModeAction::SwitchToTheater ||
            reason != DeployTransitionReason::DeathOrMenu) {
            std::printf("FAIL: ManDown did not switch to Theater\n");
            return 33;
        }
        ps.lifeState = PlayerLifeState::AliveInfantry;
        ps.health = 100.0f;
        if (sm.UpdateFromPlayerState(true, ps, true, {10.0f, 350.2f, 10.0f}, 0.14f, reason) !=
                DeployModeAction::SwitchToProjection ||
            reason != DeployTransitionReason::Revive) {
            std::printf("FAIL: Medic revive did not trigger Revive SwitchToProjection\n");
            return 34;
        }

        // (d) 阵亡 -> 巨幕，随后直接部署高速飞行飞机（speed = 80 m/s）-> 稳定切 3D
        ps.lifeState = PlayerLifeState::Dead;
        ps.health = 0.0f;
        if (sm.UpdateFromPlayerState(true, ps, true, {10.0f, 350.2f, 10.0f}, 0.06f, reason) !=
            DeployModeAction::SwitchToTheater) {
            std::printf("FAIL: Dead state did not switch to Theater\n");
            return 35;
        }
        ps.lifeState = PlayerLifeState::AliveVehicle;
        ps.entityPtr = 0x22220000ULL;
        ps.soldierPtr = 0x33330000ULL;
        ps.health = 100.0f;
        sm.UpdateFromPlayerState(true, ps, true, {0.0f, 400.0f, 0.0f}, 0.10f, reason);
        if (sm.UpdateFromPlayerState(true, ps, true, {8.0f, 400.0f, 0.0f}, 0.10f, reason) !=
            DeployModeAction::SwitchToProjection) {
            std::printf("FAIL: High-speed plane vehicle spawn did not switch to Projection\n");
            return 36;
        }

        // (e) 解析 [TheaterShortcuts] 兼容换行与分号分隔
        std::vector<TheaterShortcutItem> items;
        ParseTheaterShortcutsText(
            L"Shortcuts=ESC,button,\x83DC\x5355; TAB,switch,\x8BA1\x5206\x677F\nJ,button,\x804A\x5929\n",
            items);
        if (items.size() != 3 ||
            items[0].scanCode != 0x01 || items[0].kind != TheaterShortcutKind::Button ||
            items[1].scanCode != 0x0F || items[1].kind != TheaterShortcutKind::Switch ||
            items[2].scanCode != 0x24 || items[2].kind != TheaterShortcutKind::Button) {
            std::printf("FAIL: ParseTheaterShortcutsText failed (count=%zu)\n", items.size());
            return 37;
        }
    }

    // 8. Stage B: 6DoF 控枪、双手持枪稳定、真实枪口 shootSpace 与 VR 铁瞄散布收紧
    {
        WeaponVrSolver solver;
        Config wcfg{};
        InitDefaultBindings(wcfg);
        wcfg.enable6DoFWeapon = true;
        wcfg.enableTwoHandGrip = true;
        wcfg.weaponPitchOffsetDeg = 0.0f;
        wcfg.twoHandSmoothing = 0.0f;
        wcfg.virtualStockStrength = 0.0f;
        wcfg.muzzleForwardOffset = 0.60f;

        const Quat hmdOri{0.0f, 0.0f, 0.0f, 1.0f};
        const Vec3 hmdPos{0.0f, 1.60f, 0.0f};

        ControllerState cs{};
        cs.controllersActive = true;
        cs.rightGripPoseValid = true;
        cs.rightGripPos[0] = 0.15f; cs.rightGripPos[1] = 1.45f; cs.rightGripPos[2] = -0.30f;
        cs.rightGripOri[3] = 1.0f;
        cs.leftGripPoseValid = true;
        // 左手放在右手正前方偏右 0.20m、前方 0.35m 处，按住左手 Grip 进入双手持枪
        cs.leftGripPos[0] = 0.35f; cs.leftGripPos[1] = 1.45f; cs.leftGripPos[2] = -0.65f;
        cs.leftGripOri[3] = 1.0f;
        cs.leftGrip = 0.90f;

        const WeaponVrPose wp = solver.Update(hmdOri, hmdPos, cs, wcfg, 0.016f);
        if (!wp.valid || !wp.nearForegrip || !wp.twoHandActive) {
            std::printf("FAIL: Two-hand grip did not engage (valid=%d near=%d two=%d)\n",
                        wp.valid ? 1 : 0, wp.nearForegrip ? 1 : 0, wp.twoHandActive ? 1 : 0);
            return 38;
        }
        // 双手持枪枪管应向右偏 (+X > 0.4) 且向前 (-Z < -0.7)
        if (wp.relForward.x < 0.40f || wp.relForward.z > -0.70f) {
            std::printf("FAIL: Two-hand barrel dir wrong (%f, %f, %f)\n",
                        wp.relForward.x, wp.relForward.y, wp.relForward.z);
            return 39;
        }

        // 验证 BuildWorldShootSpace 弹丸起点为真实枪口世界坐标且朝向匹配枪管
        Mat4 eyeWorld{};
        eyeWorld.m[0] = 1.0f; eyeWorld.m[5] = 1.0f; eyeWorld.m[10] = 1.0f;
        eyeWorld.m[12] = 10.0f; eyeWorld.m[13] = 2.0f; eyeWorld.m[14] = 20.0f;
        Mat4 origShoot{};
        origShoot.m[0] = -1.0f; origShoot.m[5] = 1.0f; origShoot.m[10] = -1.0f;
        origShoot.m[12] = 10.0f; origShoot.m[13] = 2.0f; origShoot.m[14] = 20.0f;
        const Mat4 vrShoot = WeaponVrSolver::BuildWorldShootSpace(eyeWorld, origShoot, wp);
        if (vrShoot.m[8] < 0.40f || vrShoot.m[10] > -0.70f ||
            std::fabs(vrShoot.m[12] - (10.0f + wp.muzzleRelPos.x)) > 0.01f) {
            std::printf("FAIL: BuildWorldShootSpace mismatch (dir=%f,%f,%f pos=%f)\n",
                        vrShoot.m[8], vrShoot.m[9], vrShoot.m[10], vrShoot.m[12]);
            return 40;
        }

        // 验证腰射->机瞄散布收紧混合
        float dst[6]{};
        const float hip[6] = {3.0f, 7.0f, 0.11f, 15.0f, 15.0f, 0.1f};
        const float zoom[6] = {0.2f, 1.7f, 0.08f, 9.2f, 9.2f, 0.1f};
        WeaponVrSolver::BlendDispersion6(dst, hip, zoom, 1.0f);
        if (std::fabs(dst[0] - 0.2f) > 1e-4f || std::fabs(dst[1] - 1.7f) > 1e-4f) {
            std::printf("FAIL: BlendDispersion6 did not match zoom accuracy\n");
            return 41;
        }

        // 验证双模式分离：
        // (1) 6DoF 自由控枪模式 (!enableHeadAim)：护木抑制 LeftGrip (不发 G=0x22) 且屏蔽 RMB
        wcfg.enableHeadAim = false;
        MockInputSink sink2;
        InfantryControls ic(&sink2);
        ic.SetTwoHandGripSuppress(true);
        cs.leftTrigger = 0.95f;
        cs.leftGrip = 0.95f;
        ic.Update(cs, wcfg, 0.016f, true, true, true, false);
        for (const auto& e : sink2.events) {
            if ((e.kind == RecordedEvent::MouseBtn && e.dx != 0) ||
                (e.kind == RecordedEvent::Key && e.scan == 0x22)) {
                std::printf("FAIL: Suppressed RMB or LeftGrip grenade leaked in 6DoF weapon mode\n");
                return 42;
            }
        }
        // (2) 头瞄模式 (enableHeadAim = true)：维持纯 Stage A，RMB 与 LeftGrip (G=0x22) 正常转发
        wcfg.enableHeadAim = true;
        sink2.events.clear();
        ic.Update(cs, wcfg, 0.016f, true, true, true, false);
        bool sawRmb = false, sawGrenade = false;
        for (const auto& e : sink2.events) {
            if (e.kind == RecordedEvent::MouseBtn && e.dx != 0 && e.down) sawRmb = true;
            if (e.kind == RecordedEvent::Key && e.scan == 0x22 && e.down) sawGrenade = true;
        }
        if (!sawRmb || !sawGrenade) {
            std::printf("FAIL: HeadAim (Stage A) mode did not preserve RMB/LeftGrip (%d, %d)\n",
                        sawRmb ? 1 : 0, sawGrenade ? 1 : 0);
            return 43;
        }
    }

    std::printf("PASS: all infantry_controls_test checks\n");
    return 0;
}
