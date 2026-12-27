#pragma once

#include "stereo/stereo_math.h"

namespace bf1vr {

/// 单臂两骨解析 IK 求解输入（均在同一刚体空间，例如 1P 骨架模型空间或世界空间）
struct ArmIkInput {
    Vec3 shoulderPos{};
    Vec3 animElbowPos{};
    Vec3 animWristPos{};
    Vec3 targetWristPos{};
    Vec3 polePos{};              // 肘部弯曲引导极点（通常位于肩后下方）
    Quat animUpperRot{0, 0, 0, 1};
    Quat animForeRot{0, 0, 0, 1};
    Quat animHandRot{0, 0, 0, 1};
    Quat targetHandRot{0, 0, 0, 1};
};

/// 单臂两骨解析 IK 求解输出
struct ArmIkOutput {
    bool valid = false;
    Vec3 solvedElbowPos{};
    Vec3 solvedWristPos{};
    Quat upperArmRot{0, 0, 0, 1};
    Quat foreArmRot{0, 0, 0, 1};
    Quat handRot{0, 0, 0, 1};
    float foreArmRollRad = 0.0f; // 分摊到前臂 Roll 骨骼的半角扭转（已做四元数符号归一，防 180° 反拧）
};

/// 四元数基本工具（Hamilton xyzw，与 OpenXR / 寒霜骨骼局部变换一致）
Quat QuatNormalize(const Quat& q);
Quat QuatConjugate(const Quat& q);
Quat QuatMultiply(const Quat& a, const Quat& b);
Vec3 QuatRotateVec(const Quat& q, const Vec3& v);
Quat QuatFromTwoVectors(const Vec3& fromDir, const Vec3& toDir);

/// 两骨解析 IK（余弦定理 + 肘部极向量 + 前臂 Roll 半角分摊，兼容 q 与 -q 符号归一）
ArmIkOutput SolveTwoBoneArm(const ArmIkInput& in);

/// 根据右手目标 6DoF 位姿与原版动画中「右手 -> Wep_Root」的握持相对关系，计算 Wep_Root 目标位姿（支持 360° 检视）
void ComputeWepRootFromRightHand(
    const Vec3& targetHandPos,
    const Quat& targetHandRot,
    const Vec3& animHandPos,
    const Quat& animHandRot,
    const Vec3& animWepPos,
    const Quat& animWepRot,
    Vec3& outWepPos,
    Quat& outWepRot);

} // namespace bf1vr
