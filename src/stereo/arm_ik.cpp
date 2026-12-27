#include "stereo/arm_ik.h"

#include <algorithm>
#include <cmath>

namespace bf1vr {

namespace {

inline Vec3 Add3(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 Sub3(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 Scale3(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross3(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}
inline float Len3(const Vec3& v) { return std::sqrt(Dot3(v, v)); }
inline Vec3 Norm3(const Vec3& v, const Vec3& fallback) {
    const float l = Len3(v);
    if (l < 1e-6f) return fallback;
    return Scale3(v, 1.0f / l);
}

} // namespace

Quat QuatNormalize(const Quat& q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n < 1e-6f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    const float inv = 1.0f / n;
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

Quat QuatConjugate(const Quat& q) {
    return {-q.x, -q.y, -q.z, q.w};
}

Quat QuatMultiply(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z
    };
}

Vec3 QuatRotateVec(const Quat& q, const Vec3& v) {
    const Vec3 qv{q.x, q.y, q.z};
    const Vec3 t = Scale3(Cross3(qv, v), 2.0f);
    return Add3(Add3(v, Scale3(t, q.w)), Cross3(qv, t));
}

Quat QuatFromTwoVectors(const Vec3& fromDir, const Vec3& toDir) {
    const Vec3 f = Norm3(fromDir, {0.0f, 0.0f, 1.0f});
    const Vec3 t = Norm3(toDir, {0.0f, 0.0f, 1.0f});
    const float d = std::max(-1.0f, std::min(1.0f, Dot3(f, t)));
    if (d > 0.99999f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    if (d < -0.99999f) {
        // 180° 反向旋转：选取任意垂直正交轴
        Vec3 axis = Cross3({1.0f, 0.0f, 0.0f}, f);
        if (Len3(axis) < 1e-4f) {
            axis = Cross3({0.0f, 1.0f, 0.0f}, f);
        }
        axis = Norm3(axis, {0.0f, 1.0f, 0.0f});
        return {axis.x, axis.y, axis.z, 0.0f};
    }
    const Vec3 c = Cross3(f, t);
    return QuatNormalize({c.x, c.y, c.z, 1.0f + d});
}

ArmIkOutput SolveTwoBoneArm(const ArmIkInput& in) {
    ArmIkOutput out{};
    const Vec3 upperAnimVec = Sub3(in.animElbowPos, in.shoulderPos);
    const Vec3 foreAnimVec = Sub3(in.animWristPos, in.animElbowPos);
    const float lenUpper = Len3(upperAnimVec);
    const float lenFore = Len3(foreAnimVec);
    if (lenUpper < 0.02f || lenFore < 0.02f) {
        return out;
    }

    const Vec3 toTarget = Sub3(in.targetWristPos, in.shoulderPos);
    const float rawDist = Len3(toTarget);
    const Vec3 targetDir = Norm3(toTarget, Norm3(upperAnimVec, {0.0f, 0.0f, -1.0f}));

    // 限制目标距离在可伸展区间内（超臂展自然伸直，防止余弦定理越界产生 NaN）
    const float minReach = std::fabs(lenUpper - lenFore) + 0.005f;
    const float maxReach = (lenUpper + lenFore) - 0.002f;
    const float reachDist = std::max(minReach, std::min(maxReach, rawDist));

    // 余弦定理计算上臂沿 targetDir 的投影距离 a 与法向高度 h
    const float a = (lenUpper * lenUpper - lenFore * lenFore + reachDist * reachDist) / (2.0f * reachDist);
    const float hSq = std::max(0.0f, lenUpper * lenUpper - a * a);
    const float h = std::sqrt(hSq);

    // 由肘部极向量构造垂直于 targetDir 的弯曲平面法向
    const Vec3 poleVec = Sub3(in.polePos, in.shoulderPos);
    Vec3 bendDir = Sub3(poleVec, Scale3(targetDir, Dot3(poleVec, targetDir)));
    if (Len3(bendDir) < 1e-4f) {
        bendDir = Cross3(targetDir, {0.0f, 1.0f, 0.0f});
    }
    bendDir = Norm3(bendDir, {0.0f, -1.0f, 0.0f});

    out.solvedElbowPos = Add3(
        in.shoulderPos,
        Add3(Scale3(targetDir, a), Scale3(bendDir, h)));
    out.solvedWristPos = Add3(in.shoulderPos, Scale3(targetDir, reachDist));

    // 分别用最短弧旋转将原版上臂与前臂对齐到求解后的骨节方向
    const Vec3 newUpperDir = Norm3(Sub3(out.solvedElbowPos, in.shoulderPos), targetDir);
    const Vec3 newForeDir = Norm3(Sub3(out.solvedWristPos, out.solvedElbowPos), targetDir);

    const Quat qUpperDelta = QuatFromTwoVectors(upperAnimVec, newUpperDir);
    out.upperArmRot = QuatNormalize(QuatMultiply(qUpperDelta, in.animUpperRot));

    const Vec3 foreAfterUpper = QuatRotateVec(qUpperDelta, foreAnimVec);
    const Quat qForeDelta = QuatFromTwoVectors(foreAfterUpper, newForeDir);
    const Quat foreMidRot = QuatNormalize(QuatMultiply(qForeDelta, QuatMultiply(qUpperDelta, in.animForeRot)));

    // 计算手腕相对前臂的扭转变化量，并严格做四元数符号归一（dot >= 0），避免动画 w<0 时前臂反拧 180°
    Quat handGoal = QuatNormalize(in.targetHandRot);
    const Quat handAfterFore = QuatNormalize(QuatMultiply(qForeDelta, QuatMultiply(qUpperDelta, in.animHandRot)));
    Quat qHandDelta = QuatNormalize(QuatMultiply(handGoal, QuatConjugate(handAfterFore)));
    if (qHandDelta.w < 0.0f) {
        qHandDelta = {-qHandDelta.x, -qHandDelta.y, -qHandDelta.z, -qHandDelta.w};
    }

    // 提取沿前臂轴向的扭转分量（Swing-Twist 分解中的 Twist），分摊一半给前臂 Roll 骨骼
    const float twistProj = Dot3({qHandDelta.x, qHandDelta.y, qHandDelta.z}, newForeDir);
    const float twistAngle = 2.0f * std::atan2(twistProj, qHandDelta.w);
    out.foreArmRollRad = 0.5f * twistAngle;
    out.foreArmRot = foreMidRot;
    out.handRot = handGoal;
    out.valid = true;
    return out;
}

void ComputeWepRootFromRightHand(
    const Vec3& targetHandPos,
    const Quat& targetHandRot,
    const Vec3& animHandPos,
    const Quat& animHandRot,
    const Vec3& animWepPos,
    const Quat& animWepRot,
    Vec3& outWepPos,
    Quat& outWepRot) {
    const Quat animHandInv = QuatConjugate(QuatNormalize(animHandRot));
    const Vec3 relPosInHand = QuatRotateVec(animHandInv, Sub3(animWepPos, animHandPos));
    const Quat relRotInHand = QuatNormalize(QuatMultiply(animHandInv, QuatNormalize(animWepRot)));

    const Quat targetHandNorm = QuatNormalize(targetHandRot);
    outWepPos = Add3(targetHandPos, QuatRotateVec(targetHandNorm, relPosInHand));
    outWepRot = QuatNormalize(QuatMultiply(targetHandNorm, relRotInHand));
}

} // namespace bf1vr
