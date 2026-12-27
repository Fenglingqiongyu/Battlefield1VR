#pragma once

#include "core/config.h"
#include "input/infantry_controls.h"
#include "stereo/stereo_math.h"

#include <cstdint>

namespace bf1vr {

/// 单帧求解后的 6DoF 武器姿态（定义在 HMD 观察空间：+X 右, +Y 上, -Z 前）
struct WeaponVrPose {
    bool valid = false;
    bool twoHandActive = false;   // 是否处于左手握护木的双手稳定模式
    bool nearForegrip = false;    // 左手是否处于护木吸附范围内（用于抑制 LeftGrip 手雷误触）

    // 武器在 HMD 局部空间下的正交基（relForward 指向枪口方向）
    Vec3 relRight{1.0f, 0.0f, 0.0f};
    Vec3 relUp{0.0f, 1.0f, 0.0f};
    Vec3 relForward{0.0f, 0.0f, -1.0f};

    // 武器握把与枪口在 HMD 局部空间下的坐标（米）
    Vec3 relPos{0.16f, -0.18f, -0.35f};
    Vec3 muzzleRelPos{0.16f, -0.18f, -0.90f};
};

/// 6DoF 控枪与双手持枪稳定纯数学求解器（零 OpenXR/DX11 依赖，可直接做单元测试）
class WeaponVrSolver {
public:
    void Reset();

    /// 根据头显位姿与双控制器 6DoF 位姿（均在 OpenXR LOCAL 空间）求解单手/双手武器姿态
    WeaponVrPose Update(
        const Quat& hmdOri,
        const Vec3& hmdPos,
        const ControllerState& ctrl,
        const Config& cfg,
        float dtSec);

    /// 根据当前眼部世界矩阵与 6DoF 武器姿态构造弹丸发射空间矩阵（自动匹配原版 shootSpace 手性）
    static Mat4 BuildWorldShootSpace(
        const Mat4& eyeWorldTransform,
        const Mat4& origShootSpace,
        const WeaponVrPose& pose);

    /// 根据 6DoF 武器姿态与当前世界垂直 FOV 调整 1P 武器前景局部相机（ViewParams + 0xF90）：
    /// 同步执行 1:1 真实物理尺寸校准 (tan(22.5°)/tan(worldFovY/2)) 与 6DoF 头手分离
    static Mat4 ComputeFpLocalCamPatch(
        const Mat4& origFpLocalCam,
        const WeaponVrPose& pose,
        float worldFovYRad = 1.80f);

    /// 将 6 个 GunSwayDispersionData 浮点字段从原版腰射向机瞄精度做线性混合
    static void BlendDispersion6(
        float* dstNoZoom,
        const float* origNoZoom,
        const float* zoomVals,
        float blend);

private:
    bool m_prevTwoHand = false;
    bool m_filterInit = false;
    Vec3 m_filtFwd{0.0f, 0.0f, -1.0f};
    Vec3 m_filtUp{0.0f, 1.0f, 0.0f};
    Vec3 m_filtPos{0.16f, -0.18f, -0.35f};
};

/// Stage B 运行时 Hook 管理器：
/// 1. Hook ClientWeapon::update (0x01AED3D0)，按本地玩家 WeakPtr 严格过滤后替换 shootSpace 为真实枪口弹道；
/// 2. 在双手持枪铁瞄时收紧 GunSwayData 底层腰射散布至机瞄精度，松开/卸载时无损恢复原值。
class WeaponVrHook {
public:
    static WeaponVrHook& Instance();

    bool InitAndInstall(const Config& cfg);
    void Shutdown();

    bool IsInstalled() const;

    /// 每帧由 OpenXRBridge/CameraHook 发布最新的 6DoF 武器姿态与本地玩家上下文
    void PublishFrameContext(
        const WeaponVrPose& pose,
        const Mat4& eyeWorldTransform,
        uint64_t localPlayerPtr,
        bool onFoot3DActive,
        const Config& cfg);

    /// 发布 1P 骨架 IK 实际求解的 Wep_Root 枪口与枪管指向（配对未改写主相机矩阵，保持 bf1_weapon_vr 无反向依赖）
    void PublishExactBarrelPose(
        bool valid,
        const Mat4& unpatchedCamWorld,
        const Vec3& wepPosInCam,
        const Vec3& muzzlePosInCam,
        const Vec3& barrelFwdInCam,
        const Vec3& barrelUpInCam);

    /// 供 bf1_camera_hook 在 HookedRenderViewUpdate 中读取当前 6DoF 武器姿态以驱动 1P 前景相机
    WeaponVrPose GetLatestPose(bool& outOnFoot3D) const;

    uint64_t GetPatchedShootSpaceCount() const;
    bool IsSpreadTightened() const;

private:
    WeaponVrHook() = default;
    ~WeaponVrHook() = default;
    WeaponVrHook(const WeaponVrHook&) = delete;
    WeaponVrHook& operator=(const WeaponVrHook&) = delete;
};

} // namespace bf1vr
