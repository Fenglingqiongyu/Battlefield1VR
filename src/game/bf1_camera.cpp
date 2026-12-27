#include "game/bf1_camera.h"
#include "game/bf1_offsets.h"
#include "core/logger.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace bf1vr {

namespace {

constexpr float kRadToDeg = 57.29577951308232f;

template <typename T>
bool SafeRead(uint64_t addr, T& out) {
    if (addr < 0x10000ULL) {
        return false;
    }
    SIZE_T bytesRead = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), &out, sizeof(T), &bytesRead)) {
        return false;
    }
    return bytesRead == sizeof(T);
}

bool SafeReadBytes(uint64_t addr, void* outBuf, size_t len) {
    if (addr < 0x10000ULL || !outBuf || len == 0) {
        return false;
    }
    SIZE_T bytesRead = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), outBuf, len, &bytesRead)) {
        return false;
    }
    return bytesRead == len;
}

float Dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

float MaxMatMulIdentityError(const float a[16], const float b[16]) {
    float maxErr = 0.0f;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[r * 4 + k] * b[k * 4 + c];
            }
            float target = (r == c) ? 1.0f : 0.0f;
            maxErr = std::max(maxErr, std::fabs(sum - target));
        }
    }
    return maxErr;
}

} // namespace

CameraMonitor& CameraMonitor::Instance() {
    static CameraMonitor* instance = new CameraMonitor();
    return *instance;
}

bool CameraMonitor::InitBuildGuard() {
    if (m_guardChecked) {
        return m_buildSupported;
    }
    m_guardChecked = true;
    m_buildSupported = false;

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) {
        LOG_WARN("CameraMonitor: GetModuleHandleW(nullptr) failed; disabled");
        return false;
    }

    m_exeBase = reinterpret_cast<uint64_t>(hExe);

    IMAGE_DOS_HEADER dos{};
    if (!SafeRead(m_exeBase, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        LOG_WARN("CameraMonitor: invalid DOS header; disabled");
        return false;
    }

    IMAGE_NT_HEADERS64 nt{};
    if (!SafeRead(m_exeBase + static_cast<uint64_t>(dos.e_lfanew), nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE) {
        LOG_WARN("CameraMonitor: invalid NT header; disabled");
        return false;
    }

    m_peTimestamp = nt.FileHeader.TimeDateStamp;
    m_peSizeOfImage = nt.OptionalHeader.SizeOfImage;

    if (m_peTimestamp != kExpectedPeTimestamp || m_peSizeOfImage != kExpectedSizeOfImage) {
        LOG_INFO("CameraMonitor: PE build mismatch (ts=0x%08X size=0x%08X != expected ts=0x%08X size=0x%08X); cleanly disabled",
                 m_peTimestamp, m_peSizeOfImage, kExpectedPeTimestamp, kExpectedSizeOfImage);
        return false;
    }

    m_buildSupported = true;
    LOG_INFO("CameraMonitor: PE build guard PASSED (base=0x%llX ts=0x%08X size=0x%08X)",
             static_cast<unsigned long long>(m_exeBase), m_peTimestamp, m_peSizeOfImage);
    return true;
}

CameraSnapshot CameraMonitor::ReadCameraSnapshot() {
    CameraSnapshot snap{};
    if (!m_guardChecked) {
        InitBuildGuard();
    }
    if (!m_buildSupported) {
        snap.reason = "build_guard_disabled";
        m_lastValid = false;
        return snap;
    }

    uint64_t gameRenderer = 0;
    if (!SafeRead(m_exeBase + kGameRendererRva, gameRenderer) || gameRenderer < 0x10000ULL) {
        snap.reason = "GameRenderer_null_or_unreadable";
        m_lastValid = false;
        return snap;
    }
    snap.gameRenderer = gameRenderer;

    uint64_t renderView = 0;
    if (!SafeRead(gameRenderer + kRenderViewOffset, renderView) || renderView < 0x10000ULL) {
        snap.reason = "RenderView_null_or_unreadable";
        m_lastValid = false;
        return snap;
    }
    snap.renderView = renderView;

    // Read RenderView block [0x040 .. 0x360) in minimal RPM calls
    float transform[16]{};
    if (!SafeReadBytes(renderView + kTransformOffset, transform, sizeof(transform))) {
        snap.reason = "Transform_unreadable";
        m_lastValid = false;
        return snap;
    }

    if (!SafeRead(renderView + kFovYOffset, snap.fovYRad) ||
        !SafeRead(renderView + kNearPlaneOffset, snap.nearPlane) ||
        !SafeRead(renderView + kFarPlaneOffset, snap.farPlane) ||
        !SafeRead(renderView + kAspectOffset, snap.aspect)) {
        snap.reason = "Scalar_fields_unreadable";
        m_lastValid = false;
        return snap;
    }

    float viewMat[16]{};
    float viewInvMat[16]{};
    if (!SafeReadBytes(renderView + kViewMatrixOffset, viewMat, sizeof(viewMat)) ||
        !SafeReadBytes(renderView + kViewInvOffset, viewInvMat, sizeof(viewInvMat))) {
        snap.reason = "ViewMatrices_unreadable";
        m_lastValid = false;
        return snap;
    }

    snap.right = {transform[0], transform[1], transform[2]};
    snap.up    = {transform[4], transform[5], transform[6]};
    snap.fwd   = {transform[8], transform[9], transform[10]};
    snap.pos   = {transform[12], transform[13], transform[14]};

    snap.fovYDeg = snap.fovYRad * kRadToDeg;
    snap.yawDeg = std::atan2(snap.fwd.x, snap.fwd.z) * kRadToDeg;
    float clampedY = std::max(-1.0f, std::min(1.0f, snap.fwd.y));
    snap.pitchDeg = std::asin(clampedY) * kRadToDeg;

    float e0 = std::fabs(Dot3(snap.right, snap.right) - 1.0f);
    float e1 = std::fabs(Dot3(snap.up, snap.up) - 1.0f);
    float e2 = std::fabs(Dot3(snap.fwd, snap.fwd) - 1.0f);
    float e3 = std::fabs(Dot3(snap.right, snap.up));
    float e4 = std::fabs(Dot3(snap.right, snap.fwd));
    float e5 = std::fabs(Dot3(snap.up, snap.fwd));
    snap.orthoErr = std::max({e0, e1, e2, e3, e4, e5});

    snap.viewInvErr = MaxMatMulIdentityError(viewMat, viewInvMat);

    bool posZero = (std::fabs(snap.pos.x) < 1e-5f &&
                    std::fabs(snap.pos.y) < 1e-5f &&
                    std::fabs(snap.pos.z) < 1e-5f);
    snap.isMenu = posZero || (snap.fovYRad <= 0.01f) || (snap.aspect <= 0.01f) || (snap.orthoErr > 1e-2f);
    snap.valid = std::isfinite(snap.pos.x) && std::isfinite(snap.pos.y) && std::isfinite(snap.pos.z) &&
                 std::isfinite(snap.fovYRad) && std::isfinite(snap.aspect) &&
                 std::isfinite(snap.orthoErr) && std::isfinite(snap.viewInvErr);
    if (!snap.valid) {
        snap.reason = "non_finite_values";
    }
    m_lastValid = snap.valid;
    return snap;
}

std::string CameraMonitor::FormatSnapshot(const CameraSnapshot& snap) const {
    if (!snap.valid) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "valid=0 reason=%s",
                      snap.reason.empty() ? "unknown" : snap.reason.c_str());
        return std::string(buf);
    }

    char buf[384];
    std::snprintf(
        buf,
        sizeof(buf),
        "valid=1 isMenu=%d gr=0x%llX rv=0x%llX pos=(%.3f,%.3f,%.3f) yaw=%.2f pitch=%.2f fovY=%.2f aspect=%.4f near=%.3f far=%.1f orthoErr=%.2e viewInvErr=%.2e",
        snap.isMenu ? 1 : 0,
        static_cast<unsigned long long>(snap.gameRenderer),
        static_cast<unsigned long long>(snap.renderView),
        snap.pos.x, snap.pos.y, snap.pos.z,
        snap.yawDeg, snap.pitchDeg,
        snap.fovYDeg, snap.aspect,
        snap.nearPlane, snap.farPlane,
        snap.orthoErr, snap.viewInvErr);
    return std::string(buf);
}

void DeployModeStateMachine::NotifyManualModeSwitch() {
    m_manualOverride = true;
}

void DeployModeStateMachine::Reset() {
    m_pendingScene = DeploySceneKind::Unknown;
    m_confirmedScene = DeploySceneKind::Unknown;
    m_pendingTimer = 0.0f;
    m_deployOverviewTimer = 0.0f;
    m_swoopLandTimer = 0.0f;
    m_deathFovTimer = 0.0f;
    m_unspawnedTimer = 0.0f;
    m_aliveSettleTimer = 0.0f;
    m_lastManDownSoldierPtr = 0;
    m_sawDeployOverview = false;
    m_manualOverride = false;
    m_postDeathLock = false;
    m_hasPrevPos = false;
    m_prevPos = {};
}

DeployModeAction DeployModeStateMachine::UpdateFromPlayerState(
    bool enabled,
    const PlayerRealState& ps,
    bool camValid,
    const Vec3& camPos,
    float dtSec,
    DeployTransitionReason& outReason) {
    outReason = DeployTransitionReason::None;
    if (!enabled) {
        return DeployModeAction::None;
    }

    const float dt = (dtSec > 0.0005f) ? dtSec : 0.016f;
    float camSpeed = 0.0f;
    if (m_hasPrevPos && camValid) {
        const float dx = camPos.x - m_prevPos.x;
        const float dy = camPos.y - m_prevPos.y;
        const float dz = camPos.z - m_prevPos.z;
        camSpeed = std::sqrt(dx * dx + dy * dy + dz * dz) / dt;
    }
    if (camValid) {
        m_prevPos = camPos;
        m_hasPrevPos = true;
    }

    const PlayerLifeState life = ps.valid ? ps.lifeState : PlayerLifeState::MenuOrUnspawned;
    const bool isAlive = (life == PlayerLifeState::AliveInfantry || life == PlayerLifeState::AliveVehicle);

    // 1. 非存活 / 未部署状态（主菜单、部署总览、倒地待救、阵亡 KillCam）-> 切回巨幕模式
    if (!isAlive) {
        m_aliveSettleTimer = 0.0f;
        if (life == PlayerLifeState::ManDown && ps.soldierPtr != 0) {
            // 记录倒地士兵指针，若稍后同一实体恢复存活则识别为医疗兵救起（Revive）
            m_lastManDownSoldierPtr = ps.soldierPtr;
        } else if (life == PlayerLifeState::MenuOrUnspawned) {
            m_lastManDownSoldierPtr = 0;
        }

        // 阵亡/倒地快速响应（0.05s）；空实体去抖（0.18s）防止上下载具切座位瞬间误判退回巨幕
        const float exitDelay = (life == PlayerLifeState::Dead || life == PlayerLifeState::ManDown) ? 0.05f : 0.18f;
        m_unspawnedTimer += dt;
        if (m_unspawnedTimer >= exitDelay) {
            const bool wasDeployed = (m_confirmedScene == DeploySceneKind::DeployedInfantry);
            m_confirmedScene = DeploySceneKind::MenuOrDeploy;
            m_manualOverride = false;
            m_postDeathLock = (life == PlayerLifeState::Dead || life == PlayerLifeState::ManDown);
            if (wasDeployed) {
                outReason = DeployTransitionReason::DeathOrMenu;
                return DeployModeAction::SwitchToTheater;
            }
        }
        return DeployModeAction::None;
    }

    // 2. 玩家已控制存活的步兵或载具（含坦克/飞机/战马/载具第三人称，不受地图 farPlane 或高度限制）
    m_unspawnedTimer = 0.0f;
    m_postDeathLock = false;

    if (m_confirmedScene == DeploySceneKind::DeployedInfantry) {
        // 已处于部署存活态：始终保持（若用户手动切去巨幕操作设置/聊天，则尊重 m_manualOverride 不强拉回 3D）
        m_lastManDownSoldierPtr = 0;
        return DeployModeAction::None;
    }

    // 3. 从未部署 / 倒地态过渡到存活态：区分“医疗兵救起”与“部署俯冲”
    const bool isRevive =
        (m_lastManDownSoldierPtr != 0 &&
         ps.soldierPtr != 0 &&
         ps.soldierPtr == m_lastManDownSoldierPtr &&
         life == PlayerLifeState::AliveInfantry);

    m_aliveSettleTimer += dt;
    bool readyToEnter = false;
    if (isRevive) {
        readyToEnter = (m_aliveSettleTimer >= 0.12f);
    } else if (life == PlayerLifeState::AliveVehicle) {
        // 飞机/战马/坦克出生即带高速位移，仅等待极短防抖或天空俯冲结束即稳定切入 3D
        readyToEnter = (m_aliveSettleTimer >= 0.15f && (camSpeed <= 95.0f || m_aliveSettleTimer >= 0.85f));
    } else {
        // 步兵部署俯冲镜头通常以 > 25 m/s 从高空拉近，落地入眼瞬间降至 < 16 m/s（空降伞兵上限 1.20s 兜底）
        readyToEnter = (m_aliveSettleTimer >= 0.12f && (camSpeed < 16.0f || m_aliveSettleTimer >= 1.20f));
    }

    if (readyToEnter) {
        m_confirmedScene = DeploySceneKind::DeployedInfantry;
        m_aliveSettleTimer = 0.0f;
        m_lastManDownSoldierPtr = 0;
        if (!m_manualOverride) {
            outReason = isRevive ? DeployTransitionReason::Revive : DeployTransitionReason::Deploy;
            return DeployModeAction::SwitchToProjection;
        }
    }

    return DeployModeAction::None;
}

DeployModeAction DeployModeStateMachine::Update(
    bool enabled,
    bool valid,
    float farPlane,
    float fovYDeg,
    float pitchDeg,
    const Vec3& pos,
    bool isHoldingAds,
    float dtSec) {
    if (!enabled) {
        return DeployModeAction::None;
    }

    const float dt = (dtSec > 0.0005f) ? dtSec : 0.016f;
    float speed = 0.0f;
    float vy = 0.0f;
    if (m_hasPrevPos && valid) {
        const float dx = pos.x - m_prevPos.x;
        const float dy = pos.y - m_prevPos.y;
        const float dz = pos.z - m_prevPos.z;
        speed = std::sqrt(dx * dx + dy * dy + dz * dz) / dt;
        vy = dy / dt;
    }
    if (valid) {
        m_prevPos = pos;
        m_hasPrevPos = true;
    }

    const bool isOriginZero =
        (std::fabs(pos.x) < 0.05f && std::fabs(pos.y) < 0.05f && std::fabs(pos.z) < 0.05f);
    const bool isOriginUnitY =
        (std::fabs(pos.x) < 0.05f && std::fabs(pos.y - 1.0f) < 0.20f && std::fabs(pos.z) < 0.05f);

    // 1. True Menu / Loading reset
    if (!valid || isOriginZero || isOriginUnitY || fovYDeg < 35.0f || farPlane < 15000.0f) {
        m_sawDeployOverview = false;
        m_deployOverviewTimer = 0.0f;
        m_swoopLandTimer = 0.0f;
        m_deathFovTimer = 0.0f;
        if (m_confirmedScene != DeploySceneKind::MenuOrDeploy) {
            m_pendingTimer += dt;
            if (m_pendingTimer >= 0.35f) {
                m_confirmedScene = DeploySceneKind::MenuOrDeploy;
                m_manualOverride = false;
                m_postDeathLock = false;
                m_pendingTimer = 0.0f;
                return DeployModeAction::SwitchToTheater;
            }
        } else {
            m_pendingTimer += dt;
            if (m_pendingTimer >= 0.20f) {
                m_manualOverride = false;
                m_postDeathLock = false;
            }
        }
        return DeployModeAction::None;
    }
    m_pendingTimer = 0.0f;

    // 2. Deployed Infantry -> Death (< 56 deg without ADS for >= 0.20s) / Skip-Death sky swoop
    if (m_confirmedScene == DeploySceneKind::DeployedInfantry) {
        const bool skipDeathSkySwoop = (speed > 28.0f && vy > 12.0f);
        if (fovYDeg < 56.0f && !isHoldingAds) {
            m_deathFovTimer += dt;
        } else {
            m_deathFovTimer = 0.0f;
        }

        if (skipDeathSkySwoop || m_deathFovTimer >= 0.20f) {
            m_confirmedScene = DeploySceneKind::MenuOrDeploy;
            m_manualOverride = false;
            m_postDeathLock = true;
            m_deathFovTimer = 0.0f;
            m_sawDeployOverview = false;
            m_deployOverviewTimer = 0.0f;
            m_swoopLandTimer = 0.0f;
            return DeployModeAction::SwitchToTheater;
        }
        if (!(pos.y > 150.0f || farPlane <= 35000.0f)) {
            return DeployModeAction::None;
        }
    }

    // 3. Deploy Overview detection (outdoor & indoor/close-farPlane maps)
    const bool isDeployOverview =
        ((fovYDeg >= 52.0f && fovYDeg <= 58.0f && pitchDeg > 30.0f) ||
         (pos.y > 150.0f) ||
         (farPlane >= 25000.0f && farPlane <= 35000.0f) ||
         (farPlane >= 15000.0f && farPlane < 25000.0f && fovYDeg >= 50.0f && fovYDeg <= 58.0f));

    if (isDeployOverview) {
        m_deployOverviewTimer += dt;
        m_swoopLandTimer = 0.0f;
        m_deathFovTimer = 0.0f;
        if (m_deployOverviewTimer >= 0.20f) {
            m_sawDeployOverview = true;
            m_postDeathLock = false;
            m_manualOverride = false;
            if (m_confirmedScene != DeploySceneKind::MenuOrDeploy) {
                m_confirmedScene = DeploySceneKind::MenuOrDeploy;
                return DeployModeAction::SwitchToTheater;
            }
        }
        return DeployModeAction::None;
    }
    m_deployOverviewTimer = 0.0f;

    // 4. Deploy Overview -> Deployed Infantry transition (requires m_sawDeployOverview && !m_postDeathLock)
    if (m_sawDeployOverview && !m_postDeathLock &&
        (m_confirmedScene == DeploySceneKind::MenuOrDeploy ||
         m_confirmedScene == DeploySceneKind::Unknown)) {
        if (fovYDeg >= 58.0f && speed < 12.0f && farPlane > 35000.0f && pos.y <= 150.0f) {
            m_swoopLandTimer += dt;
            if (m_swoopLandTimer >= 0.15f) {
                m_confirmedScene = DeploySceneKind::DeployedInfantry;
                m_swoopLandTimer = 0.0f;
                if (!m_manualOverride) {
                    return DeployModeAction::SwitchToProjection;
                }
            }
        } else {
            m_swoopLandTimer = 0.0f;
        }
    }

    return DeployModeAction::None;
}

} // namespace bf1vr
