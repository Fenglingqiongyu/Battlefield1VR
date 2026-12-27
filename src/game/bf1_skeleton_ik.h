#pragma once

#include "core/config.h"
#include "input/infantry_controls.h"
#include "stereo/stereo_math.h"

#include <cstdint>

namespace bf1vr {

/// 1P 骨架 2-Bone Arm IK 单帧手部与头显输入（统一定义在 OpenXR LOCAL 空间）
struct SkeletonIkHandState {
    bool active = false;         // 仅在 6DoF 自由控枪 (!HeadAim) 且步兵 3D 模式下启用
    bool twoHandActive = false;  // 是否处于左手握护木的双手稳定模式
    bool use6DoF = false;        // 是否开启头显 6DoF 平移

    Vec3 headPos{};              // HMD LOCAL 位置
    Quat headOri{0, 0, 0, 1};    // HMD LOCAL 朝向
    Vec3 eyePosOffset{};         // 当前 6DoF 相对原点的头显平移偏移
    float gamePitchRad = 0.0f;   // 原版未改写相机的俯仰角（用于对齐 CameraJoint 到前景相机空间）

    bool leftValid = false;
    Vec3 leftPos{};              // 左手 Grip/Aim 在 OpenXR LOCAL 空间的位置
    Quat leftOri{0, 0, 0, 1};    // 左手 Aim 在 OpenXR LOCAL 空间的朝向

    bool rightValid = false;
    Vec3 rightPos{};             // 右手 Grip/Aim 在 OpenXR LOCAL 空间的位置
    Quat rightOri{0, 0, 0, 1};   // 右手 Aim 在 OpenXR LOCAL 空间的朝向

    // 双手持枪稳定模式下已平滑的枪管前向与上方（OpenXR LOCAL 空间）
    bool hasTwoHandDir = false;
    Vec3 twoHandFwdLocal{0, 0, -1};
    Vec3 twoHandUpLocal{0, 1, 0};

    // 武器仰俯微调角与枪口前伸长度（来自 vr_bf1.ini，确保 3D 枪身与弹道完全同轴）
    float weaponPitchOffsetDeg = -22.0f;
    float muzzleForwardOffset = 0.55f;
};

/// 1P 骨架 IK 求解后实际渲染枪械 (Wep_Root) 在相机空间 F 下的精确位姿（供 WeaponVrHook 对齐弹道与火光）
struct SolvedWeaponCamPose {
    bool valid = false;
    Vec3 wepPosInCam{};
    Vec3 muzzlePosInCam{};
    Vec3 barrelFwdInCam{0, 0, -1};
    Vec3 barrelUpInCam{0, 1, 0};
};

/// Stage B v3: 1P 骨架 LocalPose -> ModelPose Hook 与双臂独立 2-Bone IK 管理器
/// - Hook antFbBuildRenderTransforms 核心函数 (RVA 0x0091FC00)，不旋转 1P 前景相机，彻底消除下半身跟随手柄横转；
/// - 单手模式：左臂完全独立跟随左手柄，右臂+枪械 (Wep_Root) 跟随右手柄（支持 360° 检视）；
/// - 双手模式：右手持枪随双手连线稳定瞄准，左手自动贴合护木。
class SkeletonIkHook {
public:
    static SkeletonIkHook& Instance();

    bool InitAndInstall(const Config& cfg);
    void Shutdown();

    bool IsInstalled() const;

    /// 返回近 500ms 内是否已成功匹配并驱动本地 1P 士兵骨架（用于告知 CameraHook 切入纯眼部前景模式）
    bool IsSkeletonIkActive() const;

    /// 每帧由 OpenXRBridge 发布双控制器与头显在 OpenXR LOCAL 空间的原始位姿
    void PublishHandState(const SkeletonIkHandState& state);

    /// 返回最近一次 1P 骨架 IK 求解得到的真实 3D 枪械 (Wep_Root) 枪口与枪管指向（相机空间 F）
    bool GetSolvedWeaponCamPose(SolvedWeaponCamPose& out) const;

private:
    SkeletonIkHook() = default;
    ~SkeletonIkHook() = default;
    SkeletonIkHook(const SkeletonIkHook&) = delete;
    SkeletonIkHook& operator=(const SkeletonIkHook&) = delete;
};

} // namespace bf1vr
