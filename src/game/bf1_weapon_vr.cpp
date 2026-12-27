#include "game/bf1_weapon_vr.h"
#include "core/logger.h"
#include "game/bf1_offsets.h"

#include <MinHook.h>
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace bf1vr {

namespace {

constexpr float kDegToRad = 0.017453292519943295f;

inline Vec3 Sub3(const Vec3& a, const Vec3& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3 Add3(const Vec3& a, const Vec3& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3 Scale3(const Vec3& a, float s) {
    return {a.x * s, a.y * s, a.z * s};
}

inline float Dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross3(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline float Len3(const Vec3& v) {
    return std::sqrt(Dot3(v, v));
}

inline Vec3 Norm3(const Vec3& v, const Vec3& fallback) {
    const float len = Len3(v);
    if (len < 1e-5f) {
        return fallback;
    }
    const float inv = 1.0f / len;
    return {v.x * inv, v.y * inv, v.z * inv};
}

inline Vec3 Lerp3(const Vec3& a, const Vec3& b, float t) {
    return {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t
    };
}

// 将世界/LOCAL 空间向量投影到由 (bR, bU, bB) 构成的正交局部坐标系中
inline Vec3 WorldToLocalVec(const Vec3& v, const Vec3& bR, const Vec3& bU, const Vec3& bB) {
    return {Dot3(v, bR), Dot3(v, bU), Dot3(v, bB)};
}

// 绕局部 X 轴旋转 (u, f) 产生俯仰微调（正角度抬头，负角度压枪口）
inline void ApplyLocalPitch(Vec3& up, Vec3& fwd, float pitchRad) {
    const float c = std::cos(pitchRad);
    const float s = std::sin(pitchRad);
    const Vec3 newFwd = Norm3(Add3(Scale3(fwd, c), Scale3(up, s)), fwd);
    const Vec3 newUp = Norm3(Sub3(Scale3(up, c), Scale3(fwd, s)), up);
    fwd = newFwd;
    up = newUp;
}

// 校验 4x4 矩阵前三行是否构成合理正交基，防止异常数据破坏游戏渲染
bool IsOrthonormalBasis(const Mat4& m) {
    const Vec3 r{m.m[0], m.m[1], m.m[2]};
    const Vec3 u{m.m[4], m.m[5], m.m[6]};
    const Vec3 b{m.m[8], m.m[9], m.m[10]};
    const float lr = Len3(r);
    const float lu = Len3(u);
    const float lb = Len3(b);
    if (lr < 0.8f || lr > 1.2f || lu < 0.8f || lu > 1.2f || lb < 0.8f || lb > 1.2f) {
        return false;
    }
    return std::fabs(Dot3(r, u)) < 0.15f &&
           std::fabs(Dot3(r, b)) < 0.15f &&
           std::fabs(Dot3(u, b)) < 0.15f;
}

// ============================================================================
// ClientWeapon::update Hook 与 GunSwayData 散布缓存
// ============================================================================

using ClientWeaponUpdateFn = void(__fastcall*)(
    void* pClientWeapon,
    const void* pWeaponTransform,
    void* pArg3,
    const void* pShootSpace,
    float arg5,
    float arg6,
    uint8_t arg7,
    uint8_t arg8);

using WeaponGetShootSpaceFn = void(__fastcall*)(
    void* pWeapon,
    void* pOutShootSpace,
    const void* pFiringFunctionData,
    const void* pWeaponModifier);

struct SavedGunSwayDispersion {
    float standBase[6]{};
    float standMove[6]{};
    float crouchBase[6]{};
    float crouchMove[6]{};
    float proneBase[6]{};
    float proneMove[6]{};
    float firstShotNoZoom = 1.0f;
    bool patched = false;
};

ClientWeaponUpdateFn g_origClientWeaponUpdate = nullptr;
void* g_clientWeaponUpdateTarget = nullptr;

WeaponGetShootSpaceFn g_origClientGetShootSpace = nullptr;
void* g_clientGetShootSpaceTarget = nullptr;

WeaponGetShootSpaceFn g_origServerGetShootSpace = nullptr;
void* g_serverGetShootSpaceTarget = nullptr;

std::atomic<bool> g_installed{false};
std::atomic<bool> g_shuttingDown{false};
std::atomic<int32_t> g_inHookCount{0};
std::atomic<uint64_t> g_patchedShootSpaceCount{0};
std::atomic<bool> g_spreadTightened{false};

std::mutex g_ctxMutex;
WeaponVrPose g_latestPose{};
Mat4 g_latestEyeWorld{};
bool g_hasEyeWorld = false;
uint64_t g_localPlayerPtr = 0;
bool g_onFoot3DActive = false;
bool g_enable6DoFWeapon = true;
bool g_tightenTwoHandSpread = true;
float g_twoHandSpreadBlend = 1.0f;

bool g_hasExactBarrel = false;
Mat4 g_exactUnpatchedCam{};
WeaponVrPose g_exactBarrelPose{};

std::mutex g_swayMutex;
std::unordered_map<uint64_t, SavedGunSwayDispersion> g_savedSwayMap;

struct ScopedWeaponHookCounter {
    ScopedWeaponHookCounter() { g_inHookCount.fetch_add(1, std::memory_order_acq_rel); }
    ~ScopedWeaponHookCounter() { g_inHookCount.fetch_sub(1, std::memory_order_acq_rel); }
};

bool IsDispersionBlockSane(const float* d) {
    for (int i = 0; i < 6; ++i) {
        if (!std::isfinite(d[i])) {
            return false;
        }
    }
    return d[0] >= 0.0f && d[1] >= d[0] && d[1] <= 45.0f && d[2] >= 0.0f && d[2] <= 30.0f;
}

// 使用 SEH 安全校验目标地址是否属于当前本地玩家的 ClientWeapon
bool TryCheckWeaponOwnerAndReadSway(
    void* pClientWeapon,
    uint64_t expectedLocalPlayer,
    uint64_t& outSwayPtr) {
    outSwayPtr = 0;
    if (!pClientWeapon || expectedLocalPlayer < 0x10000ULL) {
        return false;
    }
    __try {
        const auto base = reinterpret_cast<uint64_t>(pClientWeapon);
        const uint64_t weakPtr = *reinterpret_cast<const uint64_t*>(base + kClientWeaponOwnerWeakPtrOffset);
        if (weakPtr < 0x10000ULL || (weakPtr & 0x7ULL) != 0) {
            return false;
        }
        const uint64_t tok = *reinterpret_cast<const uint64_t*>(weakPtr);
        if (tok <= 0x10008ULL || (tok & 0x7ULL) != 0) {
            return false;
        }
        const uint64_t ownerPlayer = tok - 8ULL;
        if (ownerPlayer != expectedLocalPlayer) {
            return false;
        }

        const uint64_t wfd = *reinterpret_cast<const uint64_t*>(base + kClientWeaponFiringDataOffset);
        if (wfd >= 0x10000ULL && (wfd & 0x7ULL) == 0) {
            const uint64_t sway = *reinterpret_cast<const uint64_t*>(wfd + kWeaponFiringDataSwayOffset);
            if (sway >= 0x10000ULL && (sway & 0x7ULL) == 0) {
                outSwayPtr = sway;
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outSwayPtr = 0;
        return false;
    }
}

bool TryCaptureOriginalSwaySEH(uint64_t swayAddr, SavedGunSwayDispersion* outSaved) {
    __try {
        const auto* sway = reinterpret_cast<const uint8_t*>(swayAddr);
        const auto* standNoZoomBase = reinterpret_cast<const float*>(sway + kGunSwayStandOffset + kGunSwayDispBaseOffset);
        const auto* standNoZoomMove = reinterpret_cast<const float*>(sway + kGunSwayStandOffset + kGunSwayDispMovingOffset);
        const auto* standZoomBase   = reinterpret_cast<const float*>(sway + kGunSwayStandOffset + kGunSwayStandZoomDelta + kGunSwayDispBaseOffset);
        const auto* crouchNoZoomBase = reinterpret_cast<const float*>(sway + kGunSwayCrouchOffset + kGunSwayDispBaseOffset);
        const auto* crouchNoZoomMove = reinterpret_cast<const float*>(sway + kGunSwayCrouchOffset + kGunSwayDispMovingOffset);
        const auto* crouchZoomBase   = reinterpret_cast<const float*>(sway + kGunSwayCrouchOffset + kGunSwayCrouchProneZoomDelta + kGunSwayDispBaseOffset);
        const auto* proneNoZoomBase  = reinterpret_cast<const float*>(sway + kGunSwayProneOffset + kGunSwayDispBaseOffset);
        const auto* proneNoZoomMove  = reinterpret_cast<const float*>(sway + kGunSwayProneOffset + kGunSwayDispMovingOffset);
        const auto* firstNoZoom      = reinterpret_cast<const float*>(sway + kGunSwayFirstShotNoZoomMultOffset);

        if (!IsDispersionBlockSane(standNoZoomBase) || !IsDispersionBlockSane(standZoomBase) ||
            !IsDispersionBlockSane(crouchNoZoomBase) || !IsDispersionBlockSane(crouchZoomBase)) {
            return false;
        }
        std::memcpy(outSaved->standBase, standNoZoomBase, sizeof(outSaved->standBase));
        std::memcpy(outSaved->standMove, standNoZoomMove, sizeof(outSaved->standMove));
        std::memcpy(outSaved->crouchBase, crouchNoZoomBase, sizeof(outSaved->crouchBase));
        std::memcpy(outSaved->crouchMove, crouchNoZoomMove, sizeof(outSaved->crouchMove));
        std::memcpy(outSaved->proneBase, proneNoZoomBase, sizeof(outSaved->proneBase));
        std::memcpy(outSaved->proneMove, proneNoZoomMove, sizeof(outSaved->proneMove));
        outSaved->firstShotNoZoom = *firstNoZoom;
        outSaved->patched = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryApplyBlendedSwaySEH(uint64_t swayAddr, const SavedGunSwayDispersion* saved, float blend) {
    __try {
        auto* sway = reinterpret_cast<uint8_t*>(swayAddr);
        auto* standNoZoomBase  = reinterpret_cast<float*>(sway + kGunSwayStandOffset + kGunSwayDispBaseOffset);
        auto* standNoZoomMove  = reinterpret_cast<float*>(sway + kGunSwayStandOffset + kGunSwayDispMovingOffset);
        const auto* standZoomBase = reinterpret_cast<const float*>(sway + kGunSwayStandOffset + kGunSwayStandZoomDelta + kGunSwayDispBaseOffset);
        const auto* standZoomMove = reinterpret_cast<const float*>(sway + kGunSwayStandOffset + kGunSwayStandZoomDelta + kGunSwayDispMovingOffset);

        auto* crouchNoZoomBase  = reinterpret_cast<float*>(sway + kGunSwayCrouchOffset + kGunSwayDispBaseOffset);
        auto* crouchNoZoomMove  = reinterpret_cast<float*>(sway + kGunSwayCrouchOffset + kGunSwayDispMovingOffset);
        const auto* crouchZoomBase = reinterpret_cast<const float*>(sway + kGunSwayCrouchOffset + kGunSwayCrouchProneZoomDelta + kGunSwayDispBaseOffset);
        const auto* crouchZoomMove = reinterpret_cast<const float*>(sway + kGunSwayCrouchOffset + kGunSwayCrouchProneZoomDelta + kGunSwayDispMovingOffset);

        auto* proneNoZoomBase  = reinterpret_cast<float*>(sway + kGunSwayProneOffset + kGunSwayDispBaseOffset);
        auto* proneNoZoomMove  = reinterpret_cast<float*>(sway + kGunSwayProneOffset + kGunSwayDispMovingOffset);
        const auto* proneZoomBase = reinterpret_cast<const float*>(sway + kGunSwayProneOffset + kGunSwayCrouchProneZoomDelta + kGunSwayDispBaseOffset);
        const auto* proneZoomMove = reinterpret_cast<const float*>(sway + kGunSwayProneOffset + kGunSwayCrouchProneZoomDelta + kGunSwayDispMovingOffset);

        auto* firstNoZoom = reinterpret_cast<float*>(sway + kGunSwayFirstShotNoZoomMultOffset);
        const auto* firstZoom = reinterpret_cast<const float*>(sway + kGunSwayFirstShotZoomMultOffset);

        WeaponVrSolver::BlendDispersion6(standNoZoomBase, saved->standBase, standZoomBase, blend);
        WeaponVrSolver::BlendDispersion6(standNoZoomMove, saved->standMove, standZoomMove, blend);
        WeaponVrSolver::BlendDispersion6(crouchNoZoomBase, saved->crouchBase, crouchZoomBase, blend);
        WeaponVrSolver::BlendDispersion6(crouchNoZoomMove, saved->crouchMove, crouchZoomMove, blend);
        WeaponVrSolver::BlendDispersion6(proneNoZoomBase, saved->proneBase, proneZoomBase, blend);
        WeaponVrSolver::BlendDispersion6(proneNoZoomMove, saved->proneMove, proneZoomMove, blend);
        if (std::isfinite(*firstZoom) && *firstZoom >= 0.0f && *firstZoom <= 10.0f) {
            *firstNoZoom = saved->firstShotNoZoom + (*firstZoom - saved->firstShotNoZoom) * blend;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryRestoreSingleSwaySEH(uint64_t swayAddr, const SavedGunSwayDispersion* saved) {
    __try {
        auto* sway = reinterpret_cast<uint8_t*>(swayAddr);
        std::memcpy(sway + kGunSwayStandOffset + kGunSwayDispBaseOffset, saved->standBase, sizeof(saved->standBase));
        std::memcpy(sway + kGunSwayStandOffset + kGunSwayDispMovingOffset, saved->standMove, sizeof(saved->standMove));
        std::memcpy(sway + kGunSwayCrouchOffset + kGunSwayDispBaseOffset, saved->crouchBase, sizeof(saved->crouchBase));
        std::memcpy(sway + kGunSwayCrouchOffset + kGunSwayDispMovingOffset, saved->crouchMove, sizeof(saved->crouchMove));
        std::memcpy(sway + kGunSwayProneOffset + kGunSwayDispBaseOffset, saved->proneBase, sizeof(saved->proneBase));
        std::memcpy(sway + kGunSwayProneOffset + kGunSwayDispMovingOffset, saved->proneMove, sizeof(saved->proneMove));
        *reinterpret_cast<float*>(sway + kGunSwayFirstShotNoZoomMultOffset) = saved->firstShotNoZoom;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryApplyOrRestoreSwayDispersion(uint64_t swayAddr, bool tighten, float blend) {
    if (swayAddr < 0x10000ULL) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_swayMutex);
    auto it = g_savedSwayMap.find(swayAddr);
    if (it == g_savedSwayMap.end()) {
        SavedGunSwayDispersion saved{};
        if (!TryCaptureOriginalSwaySEH(swayAddr, &saved)) {
            return false;
        }
        it = g_savedSwayMap.emplace(swayAddr, saved).first;
    }

    auto& saved = it->second;
    if (tighten && blend > 0.001f) {
        if (TryApplyBlendedSwaySEH(swayAddr, &saved, blend)) {
            saved.patched = true;
            return true;
        }
        return false;
    }
    if (saved.patched) {
        TryRestoreSingleSwaySEH(swayAddr, &saved);
        saved.patched = false;
    }
    return false;
}

void RestoreAllSavedSwayDispersions() {
    std::lock_guard<std::mutex> lock(g_swayMutex);
    for (auto& kv : g_savedSwayMap) {
        if (!kv.second.patched) {
            continue;
        }
        TryRestoreSingleSwaySEH(kv.first, &kv.second);
        kv.second.patched = false;
    }
    g_savedSwayMap.clear();
    g_spreadTightened.store(false, std::memory_order_release);
}

bool TryReadShootSpaceSEH(const void* pShootSpace, Mat4* outMat) {
    __try {
        std::memcpy(outMat->m, pShootSpace, sizeof(outMat->m));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryWriteClientWeaponBaseShootSpace(void* pClientWeapon, const Mat4& shootSpace) {
    __try {
        auto* base = reinterpret_cast<uint8_t*>(pClientWeapon);
        std::memcpy(base + kClientWeaponShootSpaceOffset, shootSpace.m, sizeof(shootSpace.m));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryWriteShootSpaceOutSEH(void* pOutShootSpace, const Mat4& shootSpace) {
    __try {
        std::memcpy(pOutShootSpace, shootSpace.m, sizeof(shootSpace.m));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 优先使用 1P 骨架 IK 实际求解的 Wep_Root 枪口与枪管指向（配对未改写主相机矩阵 F，零 AFR 眼距偏右、火光与弹道完全同轴）
Mat4 BuildActiveWorldShootSpace(
    const Mat4& eyeWorld,
    const Mat4& origShootSpace,
    const WeaponVrPose& fallbackPose) {
    bool useExact = false;
    Mat4 unpatchedCam{};
    WeaponVrPose exactPose{};
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        if (g_hasExactBarrel && g_exactBarrelPose.valid) {
            useExact = true;
            unpatchedCam = g_exactUnpatchedCam;
            exactPose = g_exactBarrelPose;
        }
    }
    if (useExact) {
        return WeaponVrSolver::BuildWorldShootSpace(unpatchedCam, origShootSpace, exactPose);
    }
    return WeaponVrSolver::BuildWorldShootSpace(eyeWorld, origShootSpace, fallbackPose);
}

void __fastcall HookedClientWeaponGetShootSpace(
    void* pClientWeapon,
    void* pOutShootSpace,
    const void* pFiringFunctionData,
    const void* pWeaponModifier) {
    ScopedWeaponHookCounter guard;
    if (!g_origClientGetShootSpace) {
        return;
    }
    g_origClientGetShootSpace(pClientWeapon, pOutShootSpace, pFiringFunctionData, pWeaponModifier);
    if (g_shuttingDown.load(std::memory_order_acquire) || !pClientWeapon || !pOutShootSpace) {
        return;
    }

    WeaponVrPose pose{};
    Mat4 eyeWorld{};
    bool hasEyeWorld = false;
    uint64_t localPlayer = 0;
    bool onFoot3D = false;
    bool enable6DoF = false;
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        pose = g_latestPose;
        eyeWorld = g_latestEyeWorld;
        hasEyeWorld = g_hasEyeWorld;
        localPlayer = g_localPlayerPtr;
        onFoot3D = g_onFoot3DActive;
        enable6DoF = g_enable6DoFWeapon;
    }
    if (!enable6DoF || !onFoot3D || !hasEyeWorld || !pose.valid || localPlayer < 0x10000ULL) {
        return;
    }

    uint64_t swayPtr = 0;
    if (!TryCheckWeaponOwnerAndReadSway(pClientWeapon, localPlayer, swayPtr)) {
        return;
    }

    Mat4 origShootSpace{};
    if (!TryReadShootSpaceSEH(pOutShootSpace, &origShootSpace) || !IsOrthonormalBasis(origShootSpace)) {
        return;
    }
    const Mat4 vrShootSpace = BuildActiveWorldShootSpace(eyeWorld, origShootSpace, pose);
    TryWriteClientWeaponBaseShootSpace(pClientWeapon, vrShootSpace);
    TryWriteShootSpaceOutSEH(pOutShootSpace, vrShootSpace);
    g_patchedShootSpaceCount.fetch_add(1, std::memory_order_relaxed);
}

void __fastcall HookedServerWeaponGetShootSpace(
    void* pServerWeapon,
    void* pOutShootSpace,
    const void* pFiringFunctionData,
    const void* pWeaponModifier) {
    ScopedWeaponHookCounter guard;
    if (!g_origServerGetShootSpace) {
        return;
    }
    g_origServerGetShootSpace(pServerWeapon, pOutShootSpace, pFiringFunctionData, pWeaponModifier);
    if (g_shuttingDown.load(std::memory_order_acquire) || !pServerWeapon || !pOutShootSpace) {
        return;
    }

    WeaponVrPose pose{};
    Mat4 eyeWorld{};
    bool hasEyeWorld = false;
    bool onFoot3D = false;
    bool enable6DoF = false;
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        pose = g_latestPose;
        eyeWorld = g_latestEyeWorld;
        hasEyeWorld = g_hasEyeWorld;
        onFoot3D = g_onFoot3DActive;
        enable6DoF = g_enable6DoFWeapon;
    }
    if (!enable6DoF || !onFoot3D || !hasEyeWorld || !pose.valid) {
        return;
    }

    Mat4 origShootSpace{};
    if (!TryReadShootSpaceSEH(pOutShootSpace, &origShootSpace) || !IsOrthonormalBasis(origShootSpace)) {
        return;
    }

    // 离线/Marne 服务端归属过滤：仅当服务端开火原点在本地玩家眼部 1.1m 范围内时才替换，绝不影响 AI 敌人
    const float dx = origShootSpace.m[12] - eyeWorld.m[12];
    const float dy = origShootSpace.m[13] - eyeWorld.m[13];
    const float dz = origShootSpace.m[14] - eyeWorld.m[14];
    if (dx * dx + dy * dy + dz * dz > 1.21f) {
        return;
    }

    const Mat4 vrShootSpace = BuildActiveWorldShootSpace(eyeWorld, origShootSpace, pose);
    TryWriteClientWeaponBaseShootSpace(pServerWeapon, vrShootSpace);
    TryWriteShootSpaceOutSEH(pOutShootSpace, vrShootSpace);
    g_patchedShootSpaceCount.fetch_add(1, std::memory_order_relaxed);
}

void __fastcall HookedClientWeaponUpdate(
    void* pClientWeapon,
    const void* pWeaponTransform,
    void* pArg3,
    const void* pShootSpace,
    float arg5,
    float arg6,
    uint8_t arg7,
    uint8_t arg8) {
    ScopedWeaponHookCounter guard;

    if (!g_origClientWeaponUpdate) {
        return;
    }
    if (g_shuttingDown.load(std::memory_order_acquire) || !pClientWeapon || !pShootSpace) {
        g_origClientWeaponUpdate(pClientWeapon, pWeaponTransform, pArg3, pShootSpace, arg5, arg6, arg7, arg8);
        return;
    }

    WeaponVrPose pose{};
    Mat4 eyeWorld{};
    bool hasEyeWorld = false;
    uint64_t localPlayer = 0;
    bool onFoot3D = false;
    bool enable6DoF = false;
    bool tightenSpread = false;
    float spreadBlend = 1.0f;
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        pose = g_latestPose;
        eyeWorld = g_latestEyeWorld;
        hasEyeWorld = g_hasEyeWorld;
        localPlayer = g_localPlayerPtr;
        onFoot3D = g_onFoot3DActive;
        enable6DoF = g_enable6DoFWeapon;
        tightenSpread = g_tightenTwoHandSpread;
        spreadBlend = g_twoHandSpreadBlend;
    }

    if (!enable6DoF || !onFoot3D || !hasEyeWorld || !pose.valid || localPlayer < 0x10000ULL) {
        g_origClientWeaponUpdate(pClientWeapon, pWeaponTransform, pArg3, pShootSpace, arg5, arg6, arg7, arg8);
        return;
    }

    // 严格按 ClientWeapon + 0x360 WeakPtr<ClientPlayer> 校验归属，绝不影响 AI 或其他玩家武器
    uint64_t swayPtr = 0;
    if (!TryCheckWeaponOwnerAndReadSway(pClientWeapon, localPlayer, swayPtr)) {
        g_origClientWeaponUpdate(pClientWeapon, pWeaponTransform, pArg3, pShootSpace, arg5, arg6, arg7, arg8);
        return;
    }

    // 双手持枪铁瞄时收紧底层 GunSwayData 腰射散布至机瞄精准度，松开时自动恢复
    if (swayPtr >= 0x10000ULL) {
        const bool wantTight = tightenSpread && pose.twoHandActive;
        const bool tightened = TryApplyOrRestoreSwayDispersion(swayPtr, wantTight, spreadBlend);
        g_spreadTightened.store(tightened, std::memory_order_release);
    }

    Mat4 origShootSpace{};
    if (!TryReadShootSpaceSEH(pShootSpace, &origShootSpace) || !IsOrthonormalBasis(origShootSpace)) {
        g_origClientWeaponUpdate(pClientWeapon, pWeaponTransform, pArg3, pShootSpace, arg5, arg6, arg7, arg8);
        return;
    }

    // 使用真实 6DoF 枪口世界坐标与枪管指向构造新发射空间矩阵
    alignas(16) Mat4 vrShootSpace = BuildActiveWorldShootSpace(eyeWorld, origShootSpace, pose);
    TryWriteClientWeaponBaseShootSpace(pClientWeapon, vrShootSpace);

    const void* nextWeaponXf = (pWeaponTransform == pShootSpace)
        ? static_cast<const void*>(vrShootSpace.m)
        : pWeaponTransform;
    g_patchedShootSpaceCount.fetch_add(1, std::memory_order_relaxed);
    g_origClientWeaponUpdate(
        pClientWeapon,
        nextWeaponXf,
        pArg3,
        vrShootSpace.m,
        arg5,
        arg6,
        arg7,
        arg8);
}

} // namespace

// ============================================================================
// WeaponVrSolver 纯数学实现
// ============================================================================

void WeaponVrSolver::Reset() {
    m_prevTwoHand = false;
    m_filterInit = false;
    m_filtFwd = {0.0f, 0.0f, -1.0f};
    m_filtUp = {0.0f, 1.0f, 0.0f};
    m_filtPos = {0.16f, -0.18f, -0.35f};
}

WeaponVrPose WeaponVrSolver::Update(
    const Quat& hmdOri,
    const Vec3& hmdPos,
    const ControllerState& ctrl,
    const Config& cfg,
    float dtSec) {
    WeaponVrPose out{};
    if (!cfg.enable6DoFWeapon) {
        Reset();
        return out;
    }

    // 优先使用右手 Grip 位姿，缺失时平滑回退到右手 Aim 位姿
    const bool hasRight = ctrl.rightGripPoseValid || ctrl.aimPoseValid;
    if (!hasRight) {
        Reset();
        return out;
    }

    const Vec3 rightPosLocal = ctrl.rightGripPoseValid
        ? Vec3{ctrl.rightGripPos[0], ctrl.rightGripPos[1], ctrl.rightGripPos[2]}
        : Vec3{ctrl.aimPos[0], ctrl.aimPos[1], ctrl.aimPos[2]};
    const Quat rightOriLocal = ctrl.rightGripPoseValid
        ? Quat{ctrl.rightGripOri[0], ctrl.rightGripOri[1], ctrl.rightGripOri[2], ctrl.rightGripOri[3]}
        : Quat{ctrl.aimOri[0], ctrl.aimOri[1], ctrl.aimOri[2], ctrl.aimOri[3]};

    // 计算头显在 OpenXR LOCAL 空间中的正交基（+X右, +Y上, +Z后）
    Vec3 hmdR{}, hmdU{}, hmdB{};
    QuatToBasisRowMajor(hmdOri, hmdR, hmdU, hmdB);

    // 将右手位置与旋转对齐到 HMD 局部观察空间
    Vec3 rHandR{}, rHandU{}, rHandB{};
    QuatToBasisRowMajor(rightOriLocal, rHandR, rHandU, rHandB);
    Vec3 relPos = WorldToLocalVec(Sub3(rightPosLocal, hmdPos), hmdR, hmdU, hmdB);
    Vec3 relUp = Norm3(WorldToLocalVec(rHandU, hmdR, hmdU, hmdB), {0.0f, 1.0f, 0.0f});
    Vec3 relFwd = Norm3(WorldToLocalVec(Scale3(rHandB, -1.0f), hmdR, hmdU, hmdB), {0.0f, 0.0f, -1.0f});

    // 叠加自然握持俯仰微调（默认 -15°，贴合 PICO/Touch 握把角度）
    if (std::fabs(cfg.weaponPitchOffsetDeg) > 0.01f) {
        ApplyLocalPitch(relUp, relFwd, cfg.weaponPitchOffsetDeg * kDegToRad);
    }

    // 检测左手是否靠近护木，以及是否按下左手 Grip 进入双手持枪稳定模式
    bool nearForegrip = false;
    bool twoHand = false;
    const bool hasLeft = ctrl.leftGripPoseValid || ctrl.leftAimPoseValid;
    if (cfg.enableTwoHandGrip && hasLeft) {
        const Vec3 leftPosLocal = ctrl.leftGripPoseValid
            ? Vec3{ctrl.leftGripPos[0], ctrl.leftGripPos[1], ctrl.leftGripPos[2]}
            : Vec3{ctrl.leftAimPos[0], ctrl.leftAimPos[1], ctrl.leftAimPos[2]};
        const Vec3 leftRelPos = WorldToLocalVec(Sub3(leftPosLocal, hmdPos), hmdR, hmdU, hmdB);

        const Vec3 handDiff = Sub3(leftRelPos, relPos);
        const float along = Dot3(handDiff, relFwd);
        const Vec3 perp = Sub3(handDiff, Scale3(relFwd, along));
        const float radialDist = Len3(perp);
        const float totalDist = Len3(handDiff);

        // 进入后略微放宽退出半径（迟滞），避免边缘临界抖动
        const float enterRadius = cfg.twoHandGripRadius;
        const float activeRadius = m_prevTwoHand ? (enterRadius * 1.35f) : enterRadius;
        nearForegrip = (totalDist >= 0.08f && totalDist <= 0.85f &&
                        along >= 0.04f && along <= 0.78f &&
                        radialDist <= activeRadius);

        const float gripThreshold = m_prevTwoHand ? 0.45f : 0.65f;
        if (nearForegrip && ctrl.leftGrip >= gripThreshold) {
            twoHand = true;

            // 虚拟抵肩（Virtual Stock）：将后手锚点轻微拉向右侧锁骨肩窝，抑制远距离铁瞄手抖
            const Vec3 shoulderAnchor{0.10f, -0.15f, 0.06f};
            const float stockW = std::max(0.0f, std::min(1.0f, cfg.virtualStockStrength));
            const Vec3 rearAnchor = Lerp3(relPos, shoulderAnchor, stockW * 0.45f);

            // 枪管朝向由 后手锚点 -> 左手护木 两点连线决定
            const Vec3 twoHandFwd = Norm3(Sub3(leftRelPos, rearAnchor), relFwd);
            // 保持右手滚转朝向并正交化
            const Vec3 rightOrtho = Norm3(Cross3(twoHandFwd, relUp), {1.0f, 0.0f, 0.0f});
            const Vec3 upOrtho = Norm3(Cross3(rightOrtho, twoHandFwd), {0.0f, 1.0f, 0.0f});
            relFwd = twoHandFwd;
            relUp = upOrtho;
        }
    }
    m_prevTwoHand = twoHand;

    // 轻量指数平滑（双手模式使用 TwoHandSmoothing，单手模式保持低延迟近实时响应）
    const float smoothCfg = twoHand ? cfg.twoHandSmoothing : (cfg.twoHandSmoothing * 0.25f);
    if (!m_filterInit || smoothCfg <= 0.01f) {
        m_filtFwd = relFwd;
        m_filtUp = relUp;
        m_filtPos = relPos;
        m_filterInit = true;
    } else {
        const float clampedDt = std::max(0.001f, std::min(0.05f, dtSec));
        const float tau = 0.012f + smoothCfg * 0.095f;
        const float alpha = 1.0f - std::exp(-clampedDt / tau);
        m_filtFwd = Norm3(Lerp3(m_filtFwd, relFwd, alpha), relFwd);
        m_filtUp = Norm3(Lerp3(m_filtUp, relUp, alpha), relUp);
        m_filtPos = Lerp3(m_filtPos, relPos, alpha);
    }

    const Vec3 finalRight = Norm3(Cross3(m_filtFwd, m_filtUp), {1.0f, 0.0f, 0.0f});
    const Vec3 finalUp = Norm3(Cross3(finalRight, m_filtFwd), {0.0f, 1.0f, 0.0f});

    out.valid = true;
    out.twoHandActive = twoHand;
    out.nearForegrip = nearForegrip;
    out.relRight = finalRight;
    out.relUp = finalUp;
    out.relForward = m_filtFwd;
    out.relPos = m_filtPos;
    out.muzzleRelPos = Add3(m_filtPos, Scale3(m_filtFwd, cfg.muzzleForwardOffset));
    return out;
}

Mat4 WeaponVrSolver::BuildWorldShootSpace(
    const Mat4& eyeWorldTransform,
    const Mat4& origShootSpace,
    const WeaponVrPose& pose) {
    if (!pose.valid) {
        return origShootSpace;
    }

    // RenderView::m_Transform 的行基向量：Row0=Right(+X), Row1=Up(+Y), Row2=Back(+Z), Row3=EyePos
    const Vec3 eyeR{eyeWorldTransform.m[0], eyeWorldTransform.m[1], eyeWorldTransform.m[2]};
    const Vec3 eyeU{eyeWorldTransform.m[4], eyeWorldTransform.m[5], eyeWorldTransform.m[6]};
    const Vec3 eyeB{eyeWorldTransform.m[8], eyeWorldTransform.m[9], eyeWorldTransform.m[10]};
    const Vec3 eyeP{eyeWorldTransform.m[12], eyeWorldTransform.m[13], eyeWorldTransform.m[14]};

    auto hmdToWorldDir = [&eyeR, &eyeU, &eyeB](const Vec3& v) -> Vec3 {
        return Add3(Add3(Scale3(eyeR, v.x), Scale3(eyeU, v.y)), Scale3(eyeB, v.z));
    };

    const Vec3 barrelFwdWorld = Norm3(hmdToWorldDir(pose.relForward), Scale3(eyeB, -1.0f));
    const Vec3 barrelUpWorld = Norm3(hmdToWorldDir(pose.relUp), eyeU);
    const Vec3 barrelRightWorld = Norm3(Cross3(barrelFwdWorld, barrelUpWorld), eyeR);
    const Vec3 barrelUpOrtho = Norm3(Cross3(barrelRightWorld, barrelFwdWorld), eyeU);
    const Vec3 muzzleWorldPos = Add3(eyeP, hmdToWorldDir(pose.muzzleRelPos));

    // 自适应匹配原版 shootSpace 的前向轴符号与手性（寒霜不同武器可能用 +Z=Fwd 或 -Z=Fwd）
    const Vec3 origRow0{origShootSpace.m[0], origShootSpace.m[1], origShootSpace.m[2]};
    const Vec3 origRow1{origShootSpace.m[4], origShootSpace.m[5], origShootSpace.m[6]};
    const Vec3 origRow2{origShootSpace.m[8], origShootSpace.m[9], origShootSpace.m[10]};
    const Vec3 eyeFwd = Scale3(eyeB, -1.0f);
    const bool zIsForward = (Dot3(origRow2, eyeFwd) >= 0.0f);
    const float origDet = Dot3(Cross3(origRow0, origRow1), origRow2);

    const Vec3 row2 = zIsForward ? barrelFwdWorld : Scale3(barrelFwdWorld, -1.0f);
    const Vec3 row1 = barrelUpOrtho;
    Vec3 row0 = zIsForward ? Scale3(barrelRightWorld, -1.0f) : barrelRightWorld;
    // 确保 3x3 行列式符号与原版 shootSpace 完全一致
    if (Dot3(Cross3(row0, row1), row2) * origDet < 0.0f) {
        row0 = Scale3(row0, -1.0f);
    }

    Mat4 out = origShootSpace;
    out.m[0] = row0.x; out.m[1] = row0.y; out.m[2] = row0.z; out.m[3] = 0.0f;
    out.m[4] = row1.x; out.m[5] = row1.y; out.m[6] = row1.z; out.m[7] = 0.0f;
    out.m[8] = row2.x; out.m[9] = row2.y; out.m[10] = row2.z; out.m[11] = 0.0f;
    out.m[12] = muzzleWorldPos.x;
    out.m[13] = muzzleWorldPos.y;
    out.m[14] = muzzleWorldPos.z;
    out.m[15] = origShootSpace.m[15];
    return out;
}

Mat4 WeaponVrSolver::ComputeFpLocalCamPatch(
    const Mat4& origFpLocalCam,
    const WeaponVrPose& pose,
    float worldFovYRad) {
    if (!pose.valid || !IsOrthonormalBasis(origFpLocalCam)) {
        return origFpLocalCam;
    }

    // 1. 寒霜前景 1:1 真实物理尺寸校准（前景通道固定 ~45° 垂直 FOV，而 VR 世界约 95°~115°）：
    //    将前景相机的 Right/Up 两行乘以 g = tan(22.5°) / tan(worldFovY/2)，消除 3.5 倍放大失真，
    //    使游戏内枪械与手部的物理尺寸严格 1:1 匹配真实 VR 手柄空间尺度
    float lifeScale = 1.0f;
    if (worldFovYRad > 0.7854f && worldFovYRad < 2.80f) {
        constexpr float kTanHalfFgFov = 0.41421356237309503f; // tan(22.5°)
        const float tanHalfWorld = std::tan(0.5f * worldFovYRad);
        if (tanHalfWorld > kTanHalfFgFov) {
            lifeScale = std::max(0.28f, std::min(1.0f, kTanHalfFgFov / tanHalfWorld));
        }
    }

    // 2. 标称默认持枪基准点（HMD 局部空间）：
    //    当武器相对默认基准点偏移/旋转 deltaG 时，将 1P 前景相机反向偏移/旋转 deltaG^{-1}，
    //    在 1:1 真实尺度下实现头手分离、贴脸举枪铁瞄与 360° 检视
    const Vec3 nominalPos{0.16f, -0.18f, -0.35f};
    const Vec3 deltaPos = Sub3(pose.relPos, nominalPos);

    // 武器相对 HMD 的旋转矩阵 G（行基：R=relRight, U=relUp, B=-relForward）
    const Vec3 wR = pose.relRight;
    const Vec3 wU = pose.relUp;
    const Vec3 wB = Scale3(pose.relForward, -1.0f);

    // 构造 G^{-1}（刚体逆变换：R^T 与 -R^T * deltaPos）
    Mat4 invDelta{};
    invDelta.m[0] = wR.x; invDelta.m[1] = wU.x; invDelta.m[2]  = wB.x; invDelta.m[3]  = 0.0f;
    invDelta.m[4] = wR.y; invDelta.m[5] = wU.y; invDelta.m[6]  = wB.y; invDelta.m[7]  = 0.0f;
    invDelta.m[8] = wR.z; invDelta.m[9] = wU.z; invDelta.m[10] = wB.z; invDelta.m[11] = 0.0f;
    invDelta.m[12] = -Dot3(deltaPos, wR);
    invDelta.m[13] = -Dot3(deltaPos, wU);
    invDelta.m[14] = -Dot3(deltaPos, wB);
    invDelta.m[15] = 1.0f;

    Mat4 origFull = origFpLocalCam;
    origFull.m[15] = 1.0f;
    Mat4 patched = MultiplyMat4(invDelta, origFull);

    // 对前景相机 Right(Row0) 与 Up(Row1) 施加 1:1 真实尺寸缩放（深度 Row2 与平移保持不变）
    patched.m[0] *= lifeScale; patched.m[1] *= lifeScale; patched.m[2] *= lifeScale;
    patched.m[4] *= lifeScale; patched.m[5] *= lifeScale; patched.m[6] *= lifeScale;
    patched.m[15] = origFpLocalCam.m[15];
    return patched;
}

void WeaponVrSolver::BlendDispersion6(
    float* dstNoZoom,
    const float* origNoZoom,
    const float* zoomVals,
    float blend) {
    const float t = std::max(0.0f, std::min(1.0f, blend));
    for (int i = 0; i < 6; ++i) {
        dstNoZoom[i] = origNoZoom[i] + (zoomVals[i] - origNoZoom[i]) * t;
    }
}

// ============================================================================
// WeaponVrHook 单例实现
// ============================================================================

WeaponVrHook& WeaponVrHook::Instance() {
    static WeaponVrHook* instance = new WeaponVrHook();
    return *instance;
}

bool WeaponVrHook::IsInstalled() const {
    return g_installed.load(std::memory_order_acquire);
}

uint64_t WeaponVrHook::GetPatchedShootSpaceCount() const {
    return g_patchedShootSpaceCount.load(std::memory_order_relaxed);
}

bool WeaponVrHook::IsSpreadTightened() const {
    return g_spreadTightened.load(std::memory_order_acquire);
}

void WeaponVrHook::PublishFrameContext(
    const WeaponVrPose& pose,
    const Mat4& eyeWorldTransform,
    uint64_t localPlayerPtr,
    bool onFoot3DActive,
    const Config& cfg) {
    bool needRestoreSway = false;
    {
        std::lock_guard<std::mutex> lock(g_ctxMutex);
        g_latestPose = pose;
        g_latestEyeWorld = eyeWorldTransform;
        g_hasEyeWorld = true;
        g_localPlayerPtr = localPlayerPtr;
        g_onFoot3DActive = onFoot3DActive;
        g_enable6DoFWeapon = cfg.enable6DoFWeapon;
        g_tightenTwoHandSpread = cfg.tightenTwoHandSpread;
        g_twoHandSpreadBlend = cfg.twoHandSpreadBlend;
        if (!onFoot3DActive) {
            g_hasExactBarrel = false;
            g_exactBarrelPose.valid = false;
        }
        needRestoreSway = !onFoot3DActive || !cfg.enable6DoFWeapon || !cfg.tightenTwoHandSpread || !pose.twoHandActive;
    }
    if (needRestoreSway && g_spreadTightened.load(std::memory_order_acquire)) {
        RestoreAllSavedSwayDispersions();
    }
}

void WeaponVrHook::PublishExactBarrelPose(
    bool valid,
    const Mat4& unpatchedCamWorld,
    const Vec3& wepPosInCam,
    const Vec3& muzzlePosInCam,
    const Vec3& barrelFwdInCam,
    const Vec3& barrelUpInCam) {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    if (!valid) {
        g_hasExactBarrel = false;
        g_exactBarrelPose.valid = false;
        return;
    }
    g_hasExactBarrel = true;
    g_exactUnpatchedCam = unpatchedCamWorld;
    g_exactBarrelPose.valid = true;
    g_exactBarrelPose.relForward = barrelFwdInCam;
    g_exactBarrelPose.relUp = barrelUpInCam;
    g_exactBarrelPose.relRight = Norm3(Cross3(barrelFwdInCam, barrelUpInCam), {1.0f, 0.0f, 0.0f});
    g_exactBarrelPose.relPos = wepPosInCam;
    g_exactBarrelPose.muzzleRelPos = muzzlePosInCam;
}

WeaponVrPose WeaponVrHook::GetLatestPose(bool& outOnFoot3D) const {
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    outOnFoot3D = g_onFoot3DActive && g_enable6DoFWeapon;
    return g_latestPose;
}

bool WeaponVrHook::InitAndInstall(const Config& cfg) {
    if (g_installed.load(std::memory_order_acquire)) {
        return true;
    }
    if (!cfg.enable6DoFWeapon) {
        LOG_INFO("WeaponVrHook: Enable6DoFWeapon=0; skipping ClientWeapon::update hook");
        return false;
    }

    const HMODULE exeMod = GetModuleHandleW(nullptr);
    if (!exeMod) {
        return false;
    }
    const auto exeBase = reinterpret_cast<uint64_t>(exeMod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exeBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(exeBase + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.TimeDateStamp != kExpectedPeTimestamp ||
        nt->OptionalHeader.SizeOfImage != kExpectedSizeOfImage) {
        LOG_WARN("WeaponVrHook: PE build mismatch (ts=0x%08lX); skipping hook",
                 nt->FileHeader.TimeDateStamp);
        return false;
    }

    auto* target = reinterpret_cast<uint8_t*>(exeBase + kClientWeaponUpdateRva);
    if (std::memcmp(target, kClientWeaponUpdatePrologue, sizeof(kClientWeaponUpdatePrologue)) != 0) {
        LOG_WARN("WeaponVrHook: ClientWeapon::update prologue mismatch at RVA 0x%08X; skipping hook",
                 kClientWeaponUpdateRva);
        return false;
    }

    g_shuttingDown.store(false, std::memory_order_release);
    if (MH_CreateHook(
            target,
            reinterpret_cast<void*>(&HookedClientWeaponUpdate),
            reinterpret_cast<void**>(&g_origClientWeaponUpdate)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        LOG_ERR("WeaponVrHook: MH_CreateHook/EnableHook failed for ClientWeapon::update");
        return false;
    }

    g_clientWeaponUpdateTarget = target;
    g_installed.store(true, std::memory_order_release);
    LOG_INFO("WeaponVrHook: installed ClientWeapon::update hook at %p (RVA 0x%08X)",
             target, kClientWeaponUpdateRva);

    // 安装 ClientWeapon::getShootSpace (vtable[31], 0x01AE1310) Hook，确保开火取弹道空间实时生效
    auto* clientGetTarget = reinterpret_cast<uint8_t*>(exeBase + kClientWeaponGetShootSpaceRva);
    if (std::memcmp(clientGetTarget, kClientWeaponGetShootSpacePrologue, sizeof(kClientWeaponGetShootSpacePrologue)) == 0) {
        if (MH_CreateHook(
                clientGetTarget,
                reinterpret_cast<void*>(&HookedClientWeaponGetShootSpace),
                reinterpret_cast<void**>(&g_origClientGetShootSpace)) == MH_OK &&
            MH_EnableHook(clientGetTarget) == MH_OK) {
            g_clientGetShootSpaceTarget = clientGetTarget;
            LOG_INFO("WeaponVrHook: installed ClientWeapon::getShootSpace hook at %p (RVA 0x%08X)",
                     clientGetTarget, kClientWeaponGetShootSpaceRva);
        }
    }

    // 安装 ServerWeapon::getShootSpace (0x01AC90C0) Hook，确保离线/Marne 本地服务端弹着点跟随 6DoF 枪管
    auto* serverGetTarget = reinterpret_cast<uint8_t*>(exeBase + kServerWeaponGetShootSpaceRva);
    if (std::memcmp(serverGetTarget, kServerWeaponGetShootSpacePrologue, sizeof(kServerWeaponGetShootSpacePrologue)) == 0) {
        if (MH_CreateHook(
                serverGetTarget,
                reinterpret_cast<void*>(&HookedServerWeaponGetShootSpace),
                reinterpret_cast<void**>(&g_origServerGetShootSpace)) == MH_OK &&
            MH_EnableHook(serverGetTarget) == MH_OK) {
            g_serverGetShootSpaceTarget = serverGetTarget;
            LOG_INFO("WeaponVrHook: installed ServerWeapon::getShootSpace hook at %p (RVA 0x%08X)",
                     serverGetTarget, kServerWeaponGetShootSpaceRva);
        }
    }
    return true;
}

void WeaponVrHook::Shutdown() {
    g_shuttingDown.store(true, std::memory_order_release);
    if (g_clientWeaponUpdateTarget) MH_DisableHook(g_clientWeaponUpdateTarget);
    if (g_clientGetShootSpaceTarget) MH_DisableHook(g_clientGetShootSpaceTarget);
    if (g_serverGetShootSpaceTarget) MH_DisableHook(g_serverGetShootSpaceTarget);
    while (g_inHookCount.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }
    RestoreAllSavedSwayDispersions();
    if (g_clientWeaponUpdateTarget) {
        MH_RemoveHook(g_clientWeaponUpdateTarget);
        g_clientWeaponUpdateTarget = nullptr;
        g_origClientWeaponUpdate = nullptr;
    }
    if (g_clientGetShootSpaceTarget) {
        MH_RemoveHook(g_clientGetShootSpaceTarget);
        g_clientGetShootSpaceTarget = nullptr;
        g_origClientGetShootSpace = nullptr;
    }
    if (g_serverGetShootSpaceTarget) {
        MH_RemoveHook(g_serverGetShootSpaceTarget);
        g_serverGetShootSpaceTarget = nullptr;
        g_origServerGetShootSpace = nullptr;
    }
    g_installed.store(false, std::memory_order_release);
}

} // namespace bf1vr
