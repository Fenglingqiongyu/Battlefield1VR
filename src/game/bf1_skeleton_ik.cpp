#include "game/bf1_skeleton_ik.h"
#include "core/logger.h"
#include "game/bf1_offsets.h"
#include "stereo/arm_ik.h"

#include <MinHook.h>
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace bf1vr {

namespace {

// 寒霜 ANT QuatTransform（32 字节：前 16B = xyz + scale，后 16B = Hamilton 四元数 xyzw）
struct AntQuatTransform {
    float px, py, pz, scale;
    float qx, qy, qz, qw;
};
static_assert(sizeof(AntQuatTransform) == 32, "AntQuatTransform must be 32 bytes");

using AntBuildRenderTransformsFn = void(__fastcall*)(
    void* ctx,
    AntQuatTransform* localPose,
    AntQuatTransform* modelPose,
    void* renderTransforms);

using AntHashBoneNameFn = uint32_t(__fastcall*)(const char* name);
using AntPoseGetBoneIndexFn = int32_t(__fastcall*)(void* poseObj, uint32_t hash, uint8_t flag);

struct RigBoneMap {
    bool resolved = false;
    bool is1pSoldierRig = false;
    int32_t cameraJoint = -1;
    int32_t leftArm = -1;
    int32_t leftForeArm = -1;
    int32_t leftForeArmRoll = -1;
    int32_t leftHand = -1;
    int32_t rightArm = -1;
    int32_t rightForeArm = -1;
    int32_t rightForeArmRoll = -1;
    int32_t rightHand = -1;
    int32_t wepRoot = -1;
    int32_t ikLeftHand = -1;
};

// 记录最近一次被 IK 覆盖的骨骼，防止动画未刷新某帧时叠加漂移
constexpr int kMaxTrackedBones = 9;
struct SavedBoneSlot {
    int32_t boneIdx = -1;
    bool valid = false;
    AntQuatTransform savedAnim{};
    AntQuatTransform lastWritten{};
};

AntBuildRenderTransformsFn g_origBuildRenderTransforms = nullptr;
void* g_buildRenderTransformsTarget = nullptr;
AntHashBoneNameFn g_antHashBoneName = nullptr;
AntPoseGetBoneIndexFn g_antPoseGetBoneIndex = nullptr;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_shuttingDown{false};
std::atomic<int32_t> g_inHookCount{0};
std::atomic<uint64_t> g_lastSolvedMs{0};

std::mutex g_stateMutex;
SkeletonIkHandState g_handState{};

std::mutex g_solvedWepMutex;
SolvedWeaponCamPose g_solvedWepPose{};
uint64_t g_solvedWepTimeMs = 0;

std::mutex g_rigCacheMutex;
std::unordered_map<uint64_t, RigBoneMap> g_rigCache;
uint64_t g_active1pPoseObj = 0;
SavedBoneSlot g_savedSlots[kMaxTrackedBones]{};
bool g_logged1pRig = false;

struct ScopedSkelHookCounter {
    ScopedSkelHookCounter() { g_inHookCount.fetch_add(1, std::memory_order_acq_rel); }
    ~ScopedSkelHookCounter() { g_inHookCount.fetch_sub(1, std::memory_order_acq_rel); }
};

inline Vec3 Add3(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 Sub3(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 Scale3(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }

inline Quat MakeAxisAngleQuat(const Vec3& axis, float rad) {
    const float half = rad * 0.5f;
    const float s = std::sin(half);
    return QuatNormalize({axis.x * s, axis.y * s, axis.z * s, std::cos(half)});
}

inline AntQuatTransform MulTransform(const AntQuatTransform& parent, const AntQuatTransform& local) {
    const Quat pq{parent.qx, parent.qy, parent.qz, parent.qw};
    const Quat lq{local.qx, local.qy, local.qz, local.qw};
    const Vec3 lp{local.px, local.py, local.pz};
    const Vec3 wp = Add3({parent.px, parent.py, parent.pz}, QuatRotateVec(pq, lp));
    const Quat wq = QuatNormalize(QuatMultiply(pq, lq));
    return {wp.x, wp.y, wp.z, 1.0f, wq.x, wq.y, wq.z, wq.w};
}

inline bool NearlyEqualTransform(const AntQuatTransform& a, const AntQuatTransform& b) {
    return std::fabs(a.px - b.px) < 1e-4f &&
           std::fabs(a.py - b.py) < 1e-4f &&
           std::fabs(a.pz - b.pz) < 1e-4f &&
           std::fabs(a.qx - b.qx) < 1e-4f &&
           std::fabs(a.qy - b.qy) < 1e-4f &&
           std::fabs(a.qz - b.qz) < 1e-4f &&
           std::fabs(a.qw - b.qw) < 1e-4f;
}

inline Quat QuatFromBasisForwardUp(const Vec3& fwd, const Vec3& up) {
    // OpenXR 惯例：-Z 为前，+Y 为上，+X = fwd x up
    const Vec3 r{
        fwd.y * up.z - fwd.z * up.y,
        fwd.z * up.x - fwd.x * up.z,
        fwd.x * up.y - fwd.y * up.x
    };
    const float rLen = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z);
    if (rLen < 1e-5f) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    const Vec3 rx = Scale3(r, 1.0f / rLen);
    const Vec3 uy{
        rx.y * (-fwd.z) - rx.z * (-fwd.y),
        rx.z * (-fwd.x) - rx.x * (-fwd.z),
        rx.x * (-fwd.y) - rx.y * (-fwd.x)
    };
    // 旋转矩阵列向量为 (rx, uy, -fwd)
    const float m00 = rx.x,  m01 = uy.x,  m02 = -fwd.x;
    const float m10 = rx.y,  m11 = uy.y,  m12 = -fwd.y;
    const float m20 = rx.z,  m21 = uy.z,  m22 = -fwd.z;
    const float tr = m00 + m11 + m22;
    Quat q{};
    if (tr > 0.0f) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return QuatNormalize(q);
}

// ============================================================================
// 纯 POD SEH 辅助函数（避免 C2712）
// ============================================================================

struct AntCtxHeader {
    void* poseObj;
    const int32_t* hierarchy;
    uint32_t boneCount;
};

bool TryReadAntCtxSEH(void* ctx, AntCtxHeader* out) {
    out->poseObj = nullptr;
    out->hierarchy = nullptr;
    out->boneCount = 0;
    __try {
        const auto* base = reinterpret_cast<const uint8_t*>(ctx);
        out->poseObj = *reinterpret_cast<void* const*>(base + kAntCtxPoseObjOffset);
        out->hierarchy = *reinterpret_cast<const int32_t* const*>(base + kAntCtxHierarchyOffset);
        out->boneCount = *reinterpret_cast<const uint32_t*>(base + kAntCtxBoneCountOffset);
        return out->poseObj != nullptr && out->hierarchy != nullptr &&
               out->boneCount >= 60u && out->boneCount <= 300u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int32_t TryLookupBoneSEH(void* poseObj, const char* name, uint32_t boneCount) {
    if (!g_antHashBoneName || !g_antPoseGetBoneIndex || !poseObj || !name) {
        return -1;
    }
    __try {
        const uint32_t h = g_antHashBoneName(name);
        const int32_t idx = g_antPoseGetBoneIndex(poseObj, h, 1);
        if (idx >= 0 && static_cast<uint32_t>(idx) < boneCount) {
            return idx;
        }
        return -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

bool TryCopyPoseInSEH(
    const AntQuatTransform* srcPose,
    const int32_t* srcHier,
    uint32_t count,
    AntQuatTransform* dstPose,
    int32_t* dstHier) {
    __try {
        std::memcpy(dstPose, srcPose, sizeof(AntQuatTransform) * count);
        std::memcpy(dstHier, srcHier, sizeof(int32_t) * count);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryWriteSingleBoneSEH(AntQuatTransform* localPose, int32_t idx, const AntQuatTransform* val) {
    __try {
        localPose[idx] = *val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ============================================================================
// 骨架识别与 2-Bone Arm IK 应用
// ============================================================================

RigBoneMap GetOrResolveRigBones(void* poseObj, uint32_t boneCount) {
    const uint64_t key = reinterpret_cast<uint64_t>(poseObj);
    {
        std::lock_guard<std::mutex> lock(g_rigCacheMutex);
        auto it = g_rigCache.find(key);
        if (it != g_rigCache.end()) {
            return it->second;
        }
    }

    RigBoneMap bm{};
    bm.resolved = true;
    bm.wepRoot = TryLookupBoneSEH(poseObj, "Wep_Root", boneCount);
    if (bm.wepRoot >= 0) {
        bm.cameraJoint = TryLookupBoneSEH(poseObj, "CameraJoint", boneCount);
        if (bm.cameraJoint < 0) {
            bm.cameraJoint = TryLookupBoneSEH(poseObj, "CameraBase", boneCount);
        }
        bm.leftArm = TryLookupBoneSEH(poseObj, "LeftArm", boneCount);
        bm.leftForeArm = TryLookupBoneSEH(poseObj, "LeftForeArm", boneCount);
        bm.leftForeArmRoll = TryLookupBoneSEH(poseObj, "LeftForeArmRoll", boneCount);
        bm.leftHand = TryLookupBoneSEH(poseObj, "LeftHand", boneCount);

        bm.rightArm = TryLookupBoneSEH(poseObj, "RightArm", boneCount);
        bm.rightForeArm = TryLookupBoneSEH(poseObj, "RightForeArm", boneCount);
        bm.rightForeArmRoll = TryLookupBoneSEH(poseObj, "RightForeArmRoll", boneCount);
        bm.rightHand = TryLookupBoneSEH(poseObj, "RightHand", boneCount);

        bm.ikLeftHand = TryLookupBoneSEH(poseObj, "IK_Joint_LeftHand", boneCount);

        bm.is1pSoldierRig =
            (bm.cameraJoint >= 0 &&
             bm.leftArm >= 0 && bm.leftForeArm >= 0 && bm.leftHand >= 0 &&
             bm.rightArm >= 0 && bm.rightForeArm >= 0 && bm.rightHand >= 0);
    }

    {
        std::lock_guard<std::mutex> lock(g_rigCacheMutex);
        if (g_rigCache.size() > 256) {
            g_rigCache.clear();
        }
        g_rigCache[key] = bm;
        if (bm.wepRoot >= 0 && !g_logged1pRig) {
            g_logged1pRig = true;
            LOG_INFO("SkeletonIkHook: %s 1P soldier rig poseObj=0x%llX bones=%u "
                     "(Cam=%d Wep=%d L=[%d,%d,%d,%d] R=[%d,%d,%d,%d] IkL=%d)",
                     bm.is1pSoldierRig ? "matched" : "partial",
                     static_cast<unsigned long long>(key), boneCount,
                     bm.cameraJoint, bm.wepRoot,
                     bm.leftArm, bm.leftForeArm, bm.leftForeArmRoll, bm.leftHand,
                     bm.rightArm, bm.rightForeArm, bm.rightForeArmRoll, bm.rightHand,
                     bm.ikLeftHand);
        }
    }
    return bm;
}

// 将单臂 IK 结果写回 localPose（按父子顺序更新 Arm -> ForeArm -> ForeArmRoll -> Hand）
void ApplyArmSolutionToLocal(
    int32_t armIdx,
    int32_t foreIdx,
    int32_t rollIdx,
    int32_t handIdx,
    const ArmIkOutput& sol,
    const int32_t* hier,
    AntQuatTransform* workLocal,
    AntQuatTransform* rigModel,
    uint32_t boneCount) {
    if (!sol.valid) {
        return;
    }

    auto setBoneWorldRot = [&](int32_t idx, const Quat& worldRot) {
        if (idx <= 0 || static_cast<uint32_t>(idx) >= boneCount) return;
        const int32_t p = hier[idx];
        const Quat parentRot = (p >= 0 && static_cast<uint32_t>(p) < boneCount)
            ? Quat{rigModel[p].qx, rigModel[p].qy, rigModel[p].qz, rigModel[p].qw}
            : Quat{0, 0, 0, 1};
        const Quat localRot = QuatNormalize(QuatMultiply(QuatConjugate(parentRot), worldRot));
        workLocal[idx].qx = localRot.x;
        workLocal[idx].qy = localRot.y;
        workLocal[idx].qz = localRot.z;
        workLocal[idx].qw = localRot.w;
        rigModel[idx] = (p >= 0 && static_cast<uint32_t>(p) < boneCount)
            ? MulTransform(rigModel[p], workLocal[idx])
            : workLocal[idx];
    };

    // 1. 上臂
    setBoneWorldRot(armIdx, sol.upperArmRot);

    // 2. 前臂（重算从父节点到前臂的模型变换，确保肘部位置精确传递）
    if (foreIdx > 0 && static_cast<uint32_t>(foreIdx) < boneCount) {
        // 若 Arm 和 ForeArm 之间存在 ArmRoll 中间骨骼，先刷新中间骨骼
        const int32_t fp = hier[foreIdx];
        if (fp > armIdx && fp < foreIdx) {
            const int32_t fpp = hier[fp];
            if (fpp >= 0 && static_cast<uint32_t>(fpp) < boneCount) {
                rigModel[fp] = MulTransform(rigModel[fpp], workLocal[fp]);
            }
        }
        setBoneWorldRot(foreIdx, sol.foreArmRot);
    }

    // 3. 前臂 Roll 骨骼分摊半角扭转（如果存在且位于 ForeArm 下）
    if (rollIdx > 0 && static_cast<uint32_t>(rollIdx) < boneCount) {
        const int32_t rp = hier[rollIdx];
        if (rp >= 0 && static_cast<uint32_t>(rp) < boneCount) {
            // 仅刷新其 rigModel，并在局部 X 轴（寒霜前臂沿骨骼轴向）叠加半角扭转
            const Quat twist = MakeAxisAngleQuat({1.0f, 0.0f, 0.0f}, sol.foreArmRollRad);
            const Quat curL{workLocal[rollIdx].qx, workLocal[rollIdx].qy, workLocal[rollIdx].qz, workLocal[rollIdx].qw};
            const Quat newL = QuatNormalize(QuatMultiply(curL, twist));
            workLocal[rollIdx].qx = newL.x;
            workLocal[rollIdx].qy = newL.y;
            workLocal[rollIdx].qz = newL.z;
            workLocal[rollIdx].qw = newL.w;
            rigModel[rollIdx] = MulTransform(rigModel[rp], workLocal[rollIdx]);
        }
    }

    // 4. 手掌
    if (handIdx > 0 && static_cast<uint32_t>(handIdx) < boneCount) {
        // 确保手掌父链最新
        const int32_t hp = hier[handIdx];
        if (hp > foreIdx && hp < handIdx) {
            const int32_t hpp = hier[hp];
            if (hpp >= 0 && static_cast<uint32_t>(hpp) < boneCount) {
                rigModel[hp] = MulTransform(rigModel[hpp], workLocal[hp]);
            }
        }
        setBoneWorldRot(handIdx, sol.handRot);
    }
}

void Apply1pSkeletonIk(
    const AntCtxHeader& hdr,
    const RigBoneMap& bm,
    const SkeletonIkHandState& st,
    AntQuatTransform* localPose) {
    // 拷贝一份局部副本在栈/临时缓冲区做 FK 与 IK，确保过程无部分写入风险
    std::vector<AntQuatTransform> workLocal(hdr.boneCount);
    std::vector<int32_t> hier(hdr.boneCount);
    if (!TryCopyPoseInSEH(localPose, hdr.hierarchy, hdr.boneCount, workLocal.data(), hier.data())) {
        return;
    }

    const int32_t trackedIndices[kMaxTrackedBones] = {
        bm.leftArm, bm.leftForeArm, bm.leftForeArmRoll, bm.leftHand,
        bm.rightArm, bm.rightForeArm, bm.rightForeArmRoll, bm.rightHand,
        bm.wepRoot
    };

    // 1. 恢复上一帧我们写入但本帧动画未刷新的骨骼，避免多帧叠加漂移
    {
        std::lock_guard<std::mutex> lock(g_rigCacheMutex);
        const uint64_t poseKey = reinterpret_cast<uint64_t>(hdr.poseObj);
        if (g_active1pPoseObj != poseKey) {
            g_active1pPoseObj = poseKey;
            for (int i = 0; i < kMaxTrackedBones; ++i) {
                g_savedSlots[i].valid = false;
            }
        }
        for (int i = 0; i < kMaxTrackedBones; ++i) {
            const int32_t b = trackedIndices[i];
            if (b < 0 || static_cast<uint32_t>(b) >= hdr.boneCount) {
                continue;
            }
            if (g_savedSlots[i].valid &&
                g_savedSlots[i].boneIdx == b &&
                NearlyEqualTransform(workLocal[b], g_savedSlots[i].lastWritten)) {
                workLocal[b] = g_savedSlots[i].savedAnim;
            } else {
                g_savedSlots[i].boneIdx = b;
                g_savedSlots[i].savedAnim = workLocal[b];
                g_savedSlots[i].valid = true;
            }
        }
    }

    // 2. 计算 1P 骨架模型空间前向运动学（根节点 Reference 固定为单位变换）
    std::vector<AntQuatTransform> rigModel(hdr.boneCount);
    rigModel[0] = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    for (uint32_t i = 1; i < hdr.boneCount; ++i) {
        const int32_t p = hier[i];
        if (p >= 0 && static_cast<uint32_t>(p) < i) {
            rigModel[i] = MulTransform(rigModel[p], workLocal[i]);
        } else {
            rigModel[i] = workLocal[i];
        }
    }

    // 3. 构造 OpenXR LOCAL -> 1P 骨架空间的相机坐标基 F：
    //    寒霜 CameraJoint 为 +X 左、+Y 上、+Z 前且不含俯仰；绕 Y 转 180° 后对齐 OpenXR (+X 右, +Y 上, -Z 前)，
    //    再叠加原版相机俯仰角 gamePitchRad，即可将手柄 6DoF 位姿精确映射至 1P 骨架空间
    const AntQuatTransform& camJ = rigModel[bm.cameraJoint];
    const Quat camJRot{camJ.qx, camJ.qy, camJ.qz, camJ.qw};
    const Quat rotY180{0.0f, 1.0f, 0.0f, 0.0f};
    const Quat rotPitch = MakeAxisAngleQuat({1.0f, 0.0f, 0.0f}, st.gamePitchRad);
    const Quat F_rot = QuatNormalize(QuatMultiply(QuatMultiply(camJRot, rotY180), rotPitch));
    const Vec3 F_pos{camJ.px, camJ.py, camJ.pz};

    // 缓存原版动画中的右手、左手与 Wep_Root 模型位姿（用于保持原版枪械握持关系）
    const AntQuatTransform animRHand = rigModel[bm.rightHand];
    const AntQuatTransform animLHand = rigModel[bm.leftHand];
    const AntQuatTransform animWep = rigModel[bm.wepRoot];

    auto localToRigPos = [&](const Vec3& xrLocalPos) -> Vec3 {
        Vec3 rel = Sub3(xrLocalPos, st.headPos);
        if (st.use6DoF) {
            rel = Add3(rel, st.eyePosOffset);
        }
        return Add3(F_pos, QuatRotateVec(F_rot, rel));
    };

    // 4. 求解右手 2-Bone Arm IK（驱动持枪手 + Wep_Root）
    bool solvedRight = false;
    Vec3 solvedRightWristPos{animRHand.px, animRHand.py, animRHand.pz};
    Quat solvedRightHandRot{animRHand.qx, animRHand.qy, animRHand.qz, animRHand.qw};

    if (st.rightValid) {
        constexpr float kDegToRad = 0.017453292519943295f;
        const Quat pitchAdj = MakeAxisAngleQuat({1.0f, 0.0f, 0.0f}, st.weaponPitchOffsetDeg * kDegToRad);
        const Quat singleHandOri = QuatNormalize(QuatMultiply(QuatNormalize(st.rightOri), pitchAdj));
        const Quat ctrlRotLocal = (st.twoHandActive && st.hasTwoHandDir)
            ? QuatFromBasisForwardUp(st.twoHandFwdLocal, st.twoHandUpLocal)
            : singleHandOri;

        // 目标手掌朝向：F * ctrlRot * F^-1 * animHandRot（自然保持原版手枪握把角度，旋转手柄可 360° 检视）
        const Quat handDeltaRig = QuatNormalize(QuatMultiply(QuatMultiply(F_rot, ctrlRotLocal), QuatConjugate(F_rot)));
        const Quat animRRot{animRHand.qx, animRHand.qy, animRHand.qz, animRHand.qw};
        const Quat targetRRot = QuatNormalize(QuatMultiply(handDeltaRig, animRRot));

        // 举枪舒适出瞳前伸补偿：沿右手持枪方向前推 4.0cm、微降 1.0cm，兼顾自然出瞳距离与真实枪身比例
        const Vec3 rightPosAdjusted = Add3(st.rightPos, QuatRotateVec(ctrlRotLocal, {0.0f, -0.010f, -0.040f}));

        ArmIkInput rIn{};
        rIn.shoulderPos = {rigModel[bm.rightArm].px, rigModel[bm.rightArm].py, rigModel[bm.rightArm].pz};
        rIn.animElbowPos = {rigModel[bm.rightForeArm].px, rigModel[bm.rightForeArm].py, rigModel[bm.rightForeArm].pz};
        rIn.animWristPos = {animRHand.px, animRHand.py, animRHand.pz};
        rIn.targetWristPos = localToRigPos(rightPosAdjusted);
        rIn.polePos = Add3(rIn.shoulderPos, QuatRotateVec(F_rot, {0.35f, -0.45f, 0.20f}));
        rIn.animUpperRot = {rigModel[bm.rightArm].qx, rigModel[bm.rightArm].qy, rigModel[bm.rightArm].qz, rigModel[bm.rightArm].qw};
        rIn.animForeRot = {rigModel[bm.rightForeArm].qx, rigModel[bm.rightForeArm].qy, rigModel[bm.rightForeArm].qz, rigModel[bm.rightForeArm].qw};
        rIn.animHandRot = animRRot;
        rIn.targetHandRot = targetRRot;

        const ArmIkOutput rOut = SolveTwoBoneArm(rIn);
        if (rOut.valid) {
            ApplyArmSolutionToLocal(
                bm.rightArm, bm.rightForeArm, bm.rightForeArmRoll, bm.rightHand,
                rOut, hier.data(), workLocal.data(), rigModel.data(), hdr.boneCount);
            solvedRight = true;
            solvedRightWristPos = {rigModel[bm.rightHand].px, rigModel[bm.rightHand].py, rigModel[bm.rightHand].pz};
            solvedRightHandRot = {rigModel[bm.rightHand].qx, rigModel[bm.rightHand].qy, rigModel[bm.rightHand].qz, rigModel[bm.rightHand].qw};
        }
    }

    // 5. 将 Wep_Root 绑定到求解后的右手（头手分离 + 360° 检视，且绝不旋转下半身/躯干！）
    Vec3 solvedWepPos{animWep.px, animWep.py, animWep.pz};
    Quat solvedWepRot{animWep.qx, animWep.qy, animWep.qz, animWep.qw};
    if (solvedRight && bm.wepRoot > 0) {
        ComputeWepRootFromRightHand(
            solvedRightWristPos,
            solvedRightHandRot,
            {animRHand.px, animRHand.py, animRHand.pz},
            {animRHand.qx, animRHand.qy, animRHand.qz, animRHand.qw},
            {animWep.px, animWep.py, animWep.pz},
            {animWep.qx, animWep.qy, animWep.qz, animWep.qw},
            solvedWepPos,
            solvedWepRot);

        const int32_t wp = hier[bm.wepRoot];
        if (wp >= 0 && static_cast<uint32_t>(wp) < hdr.boneCount) {
            const Vec3 pPos{rigModel[wp].px, rigModel[wp].py, rigModel[wp].pz};
            const Quat pRot{rigModel[wp].qx, rigModel[wp].qy, rigModel[wp].qz, rigModel[wp].qw};
            const Quat invPRot = QuatConjugate(pRot);
            const Vec3 localWepPos = QuatRotateVec(invPRot, Sub3(solvedWepPos, pPos));
            const Quat localWepRot = QuatNormalize(QuatMultiply(invPRot, solvedWepRot));
            workLocal[bm.wepRoot] = {
                localWepPos.x, localWepPos.y, localWepPos.z, 1.0f,
                localWepRot.x, localWepRot.y, localWepRot.z, localWepRot.w
            };
            rigModel[bm.wepRoot] = MulTransform(rigModel[wp], workLocal[bm.wepRoot]);
        }

        // 发布实际 3D 枪械 (Wep_Root) 在相机空间 F 下的精确枪口与枪管指向，使子弹/火光与真实枪身完全同轴
        const Quat invFRot = QuatConjugate(F_rot);
        const Vec3 wepPosInCam = QuatRotateVec(invFRot, Sub3(solvedWepPos, F_pos));
        const Quat animWepInCam = QuatNormalize(QuatMultiply(invFRot, {animWep.qx, animWep.qy, animWep.qz, animWep.qw}));
        const Quat solvedWepInCam = QuatNormalize(QuatMultiply(invFRot, solvedWepRot));
        const Quat deltaWepInCam = QuatNormalize(QuatMultiply(solvedWepInCam, QuatConjugate(animWepInCam)));
        const Vec3 barrelFwdInCam = QuatRotateVec(deltaWepInCam, {0.0f, 0.0f, -1.0f});
        const Vec3 barrelUpInCam = QuatRotateVec(deltaWepInCam, {0.0f, 1.0f, 0.0f});
        const Vec3 muzzlePosInCam = Add3(wepPosInCam, Scale3(barrelFwdInCam, st.muzzleForwardOffset));

        std::lock_guard<std::mutex> lock(g_solvedWepMutex);
        g_solvedWepPose.valid = true;
        g_solvedWepPose.wepPosInCam = wepPosInCam;
        g_solvedWepPose.muzzlePosInCam = muzzlePosInCam;
        g_solvedWepPose.barrelFwdInCam = barrelFwdInCam;
        g_solvedWepPose.barrelUpInCam = barrelUpInCam;
        g_solvedWepTimeMs = Logger::NowMs();
    }

    // 6. 求解左手 2-Bone Arm IK：
    //    - 单手模式 (!twoHandActive)：左手完全独立跟随左手柄，彻底摆脱黏在枪上的问题！
    //    - 双手模式 (twoHandActive)：左手吸附到护木（原版 LeftHand 相对 Wep_Root 的护木锚点）
    if (st.leftValid || (st.twoHandActive && solvedRight)) {
        Vec3 targetLPos{};
        Quat targetLRot{};
        const Quat animLRot{animLHand.qx, animLHand.qy, animLHand.qz, animLHand.qw};

        if (st.twoHandActive && solvedRight) {
            // 双手握持：保持原版 LeftHand 在 Wep_Root 护木上的相对贴合位姿
            ComputeWepRootFromRightHand(
                solvedWepPos,
                solvedWepRot,
                {animWep.px, animWep.py, animWep.pz},
                {animWep.qx, animWep.qy, animWep.qz, animWep.qw},
                {animLHand.px, animLHand.py, animLHand.pz},
                animLRot,
                targetLPos,
                targetLRot);
        } else {
            // 单手自由分离模式：左手自由跟随左手柄 6DoF 位姿
            targetLPos = localToRigPos(st.leftPos);
            const Quat lCtrlRot = QuatNormalize(st.leftOri);
            const Quat lDeltaRig = QuatNormalize(QuatMultiply(QuatMultiply(F_rot, lCtrlRot), QuatConjugate(F_rot)));
            targetLRot = QuatNormalize(QuatMultiply(lDeltaRig, animLRot));
        }

        ArmIkInput lIn{};
        lIn.shoulderPos = {rigModel[bm.leftArm].px, rigModel[bm.leftArm].py, rigModel[bm.leftArm].pz};
        lIn.animElbowPos = {rigModel[bm.leftForeArm].px, rigModel[bm.leftForeArm].py, rigModel[bm.leftForeArm].pz};
        lIn.animWristPos = {animLHand.px, animLHand.py, animLHand.pz};
        lIn.targetWristPos = targetLPos;
        lIn.polePos = Add3(lIn.shoulderPos, QuatRotateVec(F_rot, {-0.35f, -0.45f, 0.20f}));
        lIn.animUpperRot = {rigModel[bm.leftArm].qx, rigModel[bm.leftArm].qy, rigModel[bm.leftArm].qz, rigModel[bm.leftArm].qw};
        lIn.animForeRot = {rigModel[bm.leftForeArm].qx, rigModel[bm.leftForeArm].qy, rigModel[bm.leftForeArm].qz, rigModel[bm.leftForeArm].qw};
        lIn.animHandRot = animLRot;
        lIn.targetHandRot = targetLRot;

        const ArmIkOutput lOut = SolveTwoBoneArm(lIn);
        if (lOut.valid) {
            ApplyArmSolutionToLocal(
                bm.leftArm, bm.leftForeArm, bm.leftForeArmRoll, bm.leftHand,
                lOut, hier.data(), workLocal.data(), rigModel.data(), hdr.boneCount);
        }
    }

    // 7. 将被修改的骨骼写回游戏 localPose 并记录 lastWritten 供下帧检测
    {
        std::lock_guard<std::mutex> lock(g_rigCacheMutex);
        for (int i = 0; i < kMaxTrackedBones; ++i) {
            const int32_t b = trackedIndices[i];
            if (b < 0 || static_cast<uint32_t>(b) >= hdr.boneCount) {
                continue;
            }
            if (TryWriteSingleBoneSEH(localPose, b, &workLocal[b])) {
                g_savedSlots[i].lastWritten = workLocal[b];
            }
        }
    }
    g_lastSolvedMs.store(Logger::NowMs(), std::memory_order_release);
}

void __fastcall HookedAntBuildRenderTransforms(
    void* ctx,
    AntQuatTransform* localPose,
    AntQuatTransform* modelPose,
    void* renderTransforms) {
    ScopedSkelHookCounter guard;

    if (!g_origBuildRenderTransforms) {
        return;
    }
    if (!g_shuttingDown.load(std::memory_order_acquire) && ctx && localPose && modelPose) {
        SkeletonIkHandState st{};
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            st = g_handState;
        }
        if (st.active && (st.rightValid || st.leftValid)) {
            AntCtxHeader hdr{};
            if (TryReadAntCtxSEH(ctx, &hdr)) {
                const RigBoneMap bm = GetOrResolveRigBones(hdr.poseObj, hdr.boneCount);
                if (bm.is1pSoldierRig) {
                    Apply1pSkeletonIk(hdr, bm, st, localPose);
                }
            }
        }
    }

    g_origBuildRenderTransforms(ctx, localPose, modelPose, renderTransforms);
}

} // namespace

SkeletonIkHook& SkeletonIkHook::Instance() {
    static SkeletonIkHook* instance = new SkeletonIkHook();
    return *instance;
}

bool SkeletonIkHook::IsInstalled() const {
    return g_installed.load(std::memory_order_acquire);
}

bool SkeletonIkHook::IsSkeletonIkActive() const {
    if (!g_installed.load(std::memory_order_acquire)) {
        return false;
    }
    const uint64_t lastMs = g_lastSolvedMs.load(std::memory_order_acquire);
    if (lastMs == 0) {
        return false;
    }
    const uint64_t nowMs = Logger::NowMs();
    return (nowMs >= lastMs) && ((nowMs - lastMs) <= 500ULL);
}

void SkeletonIkHook::PublishHandState(const SkeletonIkHandState& state) {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    g_handState = state;
}

bool SkeletonIkHook::GetSolvedWeaponCamPose(SolvedWeaponCamPose& out) const {
    std::lock_guard<std::mutex> lock(g_solvedWepMutex);
    if (!g_solvedWepPose.valid) {
        out.valid = false;
        return false;
    }
    const uint64_t nowMs = Logger::NowMs();
    if (nowMs < g_solvedWepTimeMs || (nowMs - g_solvedWepTimeMs) > 250ULL) {
        out.valid = false;
        return false;
    }
    out = g_solvedWepPose;
    return true;
}

bool SkeletonIkHook::InitAndInstall(const Config& cfg) {
    if (g_installed.load(std::memory_order_acquire)) {
        return true;
    }
    if (!cfg.enable6DoFWeapon) {
        LOG_INFO("SkeletonIkHook: Enable6DoFWeapon=0; skipping ANT 1P skeleton IK hook");
        return false;
    }

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) {
        return false;
    }
    const auto exeBase = reinterpret_cast<uint64_t>(hExe);

    // 校验 PE TimeDateStamp 与 16 字节序言，防止非目标版本误 Hook
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exeBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.TimeDateStamp != kExpectedPeTimestamp) {
        LOG_WARN("SkeletonIkHook: PE build mismatch (ts=0x%08lX); skipping hook",
                 static_cast<unsigned long>(nt->FileHeader.TimeDateStamp));
        return false;
    }

    const uint64_t targetAddr = exeBase + kAntBuildRenderTransformsRva;
    uint8_t actualPrologue[16]{};
    SIZE_T read = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(targetAddr),
                           actualPrologue, sizeof(actualPrologue), &read) ||
        read != sizeof(actualPrologue) ||
        std::memcmp(actualPrologue, kAntBuildRenderTransformsPrologue, sizeof(actualPrologue)) != 0) {
        LOG_WARN("SkeletonIkHook: antBuildRenderTransforms prologue mismatch at RVA 0x%08X; refusing to hook",
                 kAntBuildRenderTransformsRva);
        return false;
    }

    g_antHashBoneName = reinterpret_cast<AntHashBoneNameFn>(exeBase + kAntHashBoneNameRva);
    g_antPoseGetBoneIndex = reinterpret_cast<AntPoseGetBoneIndexFn>(exeBase + kAntPoseGetBoneIndexRva);

    void* target = reinterpret_cast<void*>(targetAddr);
    if (MH_CreateHook(target, reinterpret_cast<void*>(&HookedAntBuildRenderTransforms),
                      reinterpret_cast<void**>(&g_origBuildRenderTransforms)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        LOG_ERR("SkeletonIkHook: MH_CreateHook/EnableHook failed for antBuildRenderTransforms (0x%llX)",
                static_cast<unsigned long long>(targetAddr));
        g_origBuildRenderTransforms = nullptr;
        return false;
    }

    g_buildRenderTransformsTarget = target;
    g_shuttingDown.store(false, std::memory_order_release);
    g_installed.store(true, std::memory_order_release);
    LOG_INFO("SkeletonIkHook: installed 1P skeleton 2-Bone Arm IK hook at %p (RVA 0x%08X)",
             target, kAntBuildRenderTransformsRva);
    return true;
}

void SkeletonIkHook::Shutdown() {
    g_shuttingDown.store(true, std::memory_order_release);
    if (g_buildRenderTransformsTarget) {
        MH_DisableHook(g_buildRenderTransformsTarget);
    }
    while (g_inHookCount.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }
    if (g_buildRenderTransformsTarget) {
        MH_RemoveHook(g_buildRenderTransformsTarget);
        g_buildRenderTransformsTarget = nullptr;
        g_origBuildRenderTransforms = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(g_rigCacheMutex);
        g_rigCache.clear();
        g_active1pPoseObj = 0;
        g_logged1pRig = false;
    }
    g_lastSolvedMs.store(0, std::memory_order_release);
    g_installed.store(false, std::memory_order_release);
    LOG_INFO("SkeletonIkHook: cleanly removed 1P skeleton IK hook");
}

} // namespace bf1vr
