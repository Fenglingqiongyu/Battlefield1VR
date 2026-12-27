#pragma once

#include "stereo/stereo_math.h"

#include <cstdint>
#include <string>

namespace bf1vr {

struct CameraSnapshot {
    bool valid = false;
    bool isMenu = true;
    uint64_t gameRenderer = 0;
    uint64_t renderView = 0;
    Vec3 right{};
    Vec3 up{};
    Vec3 fwd{};
    Vec3 pos{};
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f;
    float fovYRad = 0.0f;
    float fovYDeg = 0.0f;
    float aspect = 0.0f;
    float nearPlane = 0.0f;
    float farPlane = 0.0f;
    float orthoErr = 0.0f;
    float viewInvErr = 0.0f;
    std::string reason;
};

class CameraMonitor {
public:
    static CameraMonitor& Instance();

    /// Checks PE TimeDateStamp and SizeOfImage once at init.
    /// Cleanly disables monitoring on mismatch (e.g., smoke_test.exe).
    bool InitBuildGuard();

    bool IsBuildSupported() const { return m_buildSupported; }
    bool IsLastSnapshotValid() const { return m_lastValid; }

    /// Strictly read-only snapshot using ReadProcessMemory for every dereference.
    CameraSnapshot ReadCameraSnapshot();

    std::string FormatSnapshot(const CameraSnapshot& snap) const;

private:
    CameraMonitor() = default;
    ~CameraMonitor() = default;
    CameraMonitor(const CameraMonitor&) = delete;
    CameraMonitor& operator=(const CameraMonitor&) = delete;

    bool m_guardChecked = false;
    bool m_buildSupported = false;
    bool m_lastValid = false;
    uint64_t m_exeBase = 0;
    uint32_t m_peTimestamp = 0;
    uint32_t m_peSizeOfImage = 0;
};

enum class DeploySceneKind : int {
    Unknown = 0,
    MenuOrDeploy,
    DeployedInfantry,
};

enum class DeployModeAction : int {
    None = 0,
    SwitchToTheater,
    SwitchToProjection,
};

// 玩家真实存活/受控实体状态（由 ClientPlayer 指针链读取）
enum class PlayerLifeState : uint8_t {
    Unknown = 0,         // 尚未采样或当前版本未验证
    MenuOrUnspawned = 1, // 主菜单、加载界面或部署总览（无受控实体）
    ManDown = 2,         // 倒地待救（等待医疗兵救起或跳过部署）
    Dead = 3,            // 阵亡 / KillCam
    AliveInfantry = 4,   // 已部署且存活的步兵（含精英兵种、固定武器）
    AliveVehicle = 5,    // 已部署且存活的载具（坦克/飞机/战马/巨兽，含第三人称）
};

struct PlayerRealState {
    bool valid = false;
    PlayerLifeState lifeState = PlayerLifeState::Unknown;
    uint64_t entityPtr = 0;  // 当前受控步兵或载具实体指针
    uint64_t soldierPtr = 0; // 玩家步兵实体指针（用于识别同一士兵被医疗兵救起）
    float health = 0.0f;
    uint64_t sampleTimeMs = 0;
};

// 视角自动切换的触发原因（用于匹配 SmoothDeploy/Death/ReviveTransition 开关）
enum class DeployTransitionReason : uint8_t {
    None = 0,
    Deploy,      // 从未部署/部署界面进入存活状态
    Revive,      // 从倒地待救 ManDown 被医疗兵救起恢复存活
    DeathOrMenu, // 阵亡、倒地待救或退回部署界面/主菜单
};

class DeployModeStateMachine {
public:
    /// 基于玩家真实状态指针的视角状态机（Stage A 主路径，全地图与载具通用）
    DeployModeAction UpdateFromPlayerState(
        bool enabled,
        const PlayerRealState& ps,
        bool camValid,
        const Vec3& camPos,
        float dtSec,
        DeployTransitionReason& outReason);

    /// 兼容旧版启发式相机状态机（仅当真实状态指针不可用时降级使用）
    DeployModeAction Update(
        bool enabled,
        bool valid,
        float farPlane,
        float fovYDeg,
        float pitchDeg,
        const Vec3& pos,
        bool isHoldingAds,
        float dtSec);
    void NotifyManualModeSwitch();
    void Reset();

    DeploySceneKind GetConfirmedScene() const { return m_confirmedScene; }
    bool SawDeployOverview() const { return m_sawDeployOverview; }

private:
    DeploySceneKind m_pendingScene = DeploySceneKind::Unknown;
    DeploySceneKind m_confirmedScene = DeploySceneKind::Unknown;
    float m_pendingTimer = 0.0f;
    float m_deployOverviewTimer = 0.0f;
    float m_swoopLandTimer = 0.0f;
    float m_deathFovTimer = 0.0f;
    float m_unspawnedTimer = 0.0f;
    float m_aliveSettleTimer = 0.0f;
    uint64_t m_lastManDownSoldierPtr = 0;
    bool m_sawDeployOverview = false;
    bool m_manualOverride = false;
    bool m_postDeathLock = false;
    bool m_hasPrevPos = false;
    Vec3 m_prevPos{};
};

} // namespace bf1vr
