#include "game/bf1_camera_hook.h"
#include "core/logger.h"
#include "game/bf1_camera.h"
#include "game/bf1_offsets.h"
#include "game/bf1_skeleton_ik.h"
#include "game/bf1_weapon_vr.h"
#include "hook/dx11_hook.h"
#include "input/infantry_controls.h"
#include "stereo/stereo_math.h"
#include "vr/openxr_bridge.h"

#include <MinHook.h>
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <intrin.h>
#include <mutex>

namespace bf1vr {

namespace {

using RenderViewUpdateFn = void(__fastcall*)(void* pRenderView);
using RenderViewOpEqFn = void*(__fastcall*)(void* dst, const void* src);
using HudSafeAreaApplyFn = void(__fastcall*)(void* hudObj, float dt);
using GetFloatProfileOptionFn = float(__fastcall*)(void* set, const char* name, float defaultVal);
using UIWidgetRenderFn = void(__fastcall*)(void* widget, void* a2, void* a3, void* a4);
using GetLocalPlayerFn = void*(__fastcall*)(void* playerMgr, int localPlayerId);
using EntityGetTypeFn = void*(__fastcall*)(void* obj);
using HealthCompHealthFn = float(__fastcall*)(void* hc);
using SoldierHealthFlagFn = bool(__fastcall*)(void* hc);

constexpr uint64_t kBfUiSystemRva = 0x03928FB0ULL;
constexpr uint64_t kGetFloatProfileOptionRva = 0x06072EC0ULL;
constexpr uint8_t kGetFloatProfileOptionPrologue[14] = {
    0x57, 0x48, 0x83, 0xEC, 0x50, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF,
};

RenderViewUpdateFn g_origRenderViewUpdate = nullptr;
void* g_renderViewUpdateTarget = nullptr;
RenderViewOpEqFn g_origRenderViewOpEq = nullptr;
void* g_renderViewOpEqTarget = nullptr;
HudSafeAreaApplyFn g_origHudSafeAreaApply = nullptr;
void* g_hudSafeAreaApplyTarget = nullptr;
GetFloatProfileOptionFn g_origGetFloatProfileOption = nullptr;
void* g_getFloatProfileOptionTarget = nullptr;
UIWidgetRenderFn g_origUIWidgetRender = nullptr;
void* g_uiWidgetRenderTarget = nullptr;

std::atomic<bool> g_hookInstalled{false};
std::atomic<bool> g_stereoActive{false};
std::atomic<bool> g_shuttingDown{false};
std::atomic<int32_t> g_inHookCount{0};
std::atomic<uint32_t> g_eyeParity{0};
std::atomic<uint64_t> g_camUpdateCount{0};
std::atomic<uint64_t> g_eyeSeq{0};

std::atomic<float> g_ipd{0.064f};
std::atomic<float> g_stereoFovDeg{104.0f};
std::atomic<float> g_projectionFovScale{0.88f};
std::atomic<bool> g_enable6DoF{false};
std::atomic<bool> g_overrideFov{true};
std::atomic<bool> g_enableHeadAim{true};
std::atomic<bool> g_afrStereo{true};
std::atomic<bool> g_disableTaa{false};
std::atomic<float> g_hudSafeAreaWidth{0.85f};
std::atomic<float> g_hudSafeAreaHeight{0.85f};
std::atomic<void*> g_hudSafeAreaObj{nullptr};

std::atomic<bool> g_panelOpen{false};
std::atomic<bool> g_anchorInit{false};
std::atomic<float> g_bodyYawAnchor{0.0f};
std::atomic<float> g_prevGameYaw{0.0f};
std::atomic<int> g_anchorJumpCount{0};

std::mutex g_syncMutex;
bool g_hasMainRv = false;
UnpatchedCameraState g_unpatchedMain{};
Mat4 g_unpatchedMainTransform{};
Mat4 g_unpatchedMainProj{};
Mat4 g_lastPatchedMainTransform{};
bool g_hasLastPatchedMain = false;
bool g_hasPrevUnpatched = false;
Mat4 g_prevUnpatchedTransform{};
Mat4 g_prevUnpatchedProj{};
float g_prevUnpatchedFovY = 1.35f;
uint64_t g_worldRendererRv0Ptr = 0;
Mat4 g_lastPatchedEyeTransform{};
bool g_hasLastPatchedEye = false;

std::mutex g_taaMutex;
uint64_t g_lastWrSettingsPtr = 0;
bool g_hasOrigAaMode = false;
uint32_t g_origAaMode = 0;

uint64_t g_latchedPresentFrame = UINT64_MAX;
int g_latchedEye = 0;
StereoHeadSample g_latchedHead{};
float g_latchedErrYaw = 0.0f;
float g_latchedErrPitch = 0.0f;
float g_latchedHmdRoll = 0.0f;

bool g_hasPrevLatched = false;
int g_prevLatchedEye = 0;
StereoHeadSample g_prevLatchedHead{};
float g_prevLatchedErrYaw = 0.0f;
float g_prevLatchedErrPitch = 0.0f;
float g_prevLatchedHmdRoll = 0.0f;

uint64_t g_exeBase = 0;

// Stage A: 玩家真实状态采样缓存（仅在游戏线程 HookedRenderViewUpdate 中刷新）
std::atomic<bool> g_playerStateVerified{false};
std::atomic<uint64_t> g_latestLocalPlayerPtr{0};
std::atomic<float> g_vrNearPlane{0.03f};
std::mutex g_playerStateMutex;
PlayerRealState g_latestPlayerState{};
uint64_t g_lastPlayerPollPresent = UINT64_MAX;
PlayerLifeState g_lastLoggedLifeState = PlayerLifeState::Unknown;

struct RawPlayerPollResult {
    bool valid;
    uint8_t lifeState;
    uint64_t localPlayerPtr;
    uint64_t entityPtr;
    uint64_t soldierPtr;
    float health;
};

// 纯 POD + SEH 保护：在游戏线程读取 ClientGameContext -> ClientPlayerManager -> LocalPlayer -> 受控实体与生命状态
bool TrySamplePlayerStateSEH(uint64_t exeBase, RawPlayerPollResult* out) {
    out->valid = false;
    out->lifeState = static_cast<uint8_t>(PlayerLifeState::MenuOrUnspawned);
    out->localPlayerPtr = 0;
    out->entityPtr = 0;
    out->soldierPtr = 0;
    out->health = 0.0f;

    __try {
        const uint64_t cgc = *reinterpret_cast<const uint64_t*>(exeBase + kClientGameContextRva);
        if (cgc < 0x10000ULL || (cgc & 0x7ULL) != 0) {
            out->valid = true;
            return true;
        }
        const uint64_t pm = *reinterpret_cast<const uint64_t*>(cgc + kClientPlayerManagerOffset);
        if (pm < 0x10000ULL || (pm & 0x7ULL) != 0) {
            out->valid = true;
            return true;
        }

        auto getLocalPlayer = reinterpret_cast<GetLocalPlayerFn>(exeBase + kGetLocalPlayerThunkRva);
        void* lpPtr = getLocalPlayer(reinterpret_cast<void*>(pm), 0);
        const uint64_t lp = reinterpret_cast<uint64_t>(lpPtr);
        if (lp < 0x10000ULL || (lp & 0x7ULL) != 0) {
            out->valid = true;
            return true;
        }
        out->localPlayerPtr = lp;

        const uint8_t inVehFlag = *reinterpret_cast<const uint8_t*>(lp + kPlayerInVehicleFlagOffset);
        const uint64_t attached = *reinterpret_cast<const uint64_t*>(lp + kPlayerAttachedControllableOffset);
        const uint64_t controlled = *reinterpret_cast<const uint64_t*>(lp + kPlayerControlledControllableOffset);

        // 解析玩家自身步兵弱指针（WeakPtr: *token - 8）
        uint64_t soldier = 0;
        const uint64_t soldierWeak = *reinterpret_cast<const uint64_t*>(lp + kPlayerSoldierWeakPtrOffset);
        if (soldierWeak >= 0x10000ULL && (soldierWeak & 0x7ULL) == 0) {
            const uint64_t tok = *reinterpret_cast<const uint64_t*>(soldierWeak);
            if (tok > 0x10008ULL && (tok & 0x7ULL) == 0) {
                soldier = tok - 8ULL;
            }
        }
        out->soldierPtr = soldier;

        // 优先识别挂载载具（坦克/飞机/战马/巨兽），否则取受控实体（步兵/固定武器）
        uint64_t activeEnt = 0;
        if ((inVehFlag & 0x80u) != 0 && attached >= 0x10000ULL && (attached & 0x7ULL) == 0) {
            activeEnt = attached;
        } else if (attached >= 0x10000ULL && (attached & 0x7ULL) == 0) {
            activeEnt = attached;
        } else if (controlled >= 0x10000ULL && (controlled & 0x7ULL) == 0) {
            activeEnt = controlled;
        }

        if (activeEnt < 0x10000ULL) {
            out->valid = true;
            out->lifeState = static_cast<uint8_t>(PlayerLifeState::MenuOrUnspawned);
            return true;
        }

        // 通过 Frostbite ClassInfo::m_ClassId 验证实体类型属于 ClientControllableEntity 继承树 [928..931]
        const uint64_t entVt = *reinterpret_cast<const uint64_t*>(activeEnt);
        if (entVt < 0x10000ULL || (entVt & 0x7ULL) != 0) {
            out->valid = true;
            return true;
        }
        auto getTypeFn = reinterpret_cast<EntityGetTypeFn>(*reinterpret_cast<const uint64_t*>(entVt));
        void* ciPtr = getTypeFn(reinterpret_cast<void*>(activeEnt));
        const uint64_t ci = reinterpret_cast<uint64_t>(ciPtr);
        if (ci < 0x10000ULL) {
            out->valid = true;
            return true;
        }
        const uint16_t cid = *reinterpret_cast<const uint16_t*>(ci + kClassInfoClassIdOffset);
        if (cid < kControllableClassIdMin || cid > kControllableClassIdMax) {
            out->valid = true;
            return true;
        }

        out->entityPtr = activeEnt;
        const bool isVehicle = (cid == kVehicleClassId);

        // 读取受控实体生命组件 [entity + 0x1D0] 并调用虚函数 health() (+0xF0)
        const uint64_t hc = *reinterpret_cast<const uint64_t*>(activeEnt + kControllableHealthCompOffset);
        if (hc < 0x10000ULL || (hc & 0x7ULL) != 0) {
            out->valid = true;
            out->lifeState = static_cast<uint8_t>(PlayerLifeState::Dead);
            return true;
        }
        const uint64_t hcVt = *reinterpret_cast<const uint64_t*>(hc);
        if (hcVt < 0x10000ULL || (hcVt & 0x7ULL) != 0) {
            out->valid = true;
            out->lifeState = static_cast<uint8_t>(PlayerLifeState::Dead);
            return true;
        }
        auto healthFn = reinterpret_cast<HealthCompHealthFn>(
            *reinterpret_cast<const uint64_t*>(hcVt + kHealthCompHealthVtableOffset));
        const float hp = healthFn(reinterpret_cast<void*>(hc));
        out->health = hp;

        // 判断生命组件是否为步兵生命组件（cid 740/741），检查 isDead(+0x148) 与 isManDown(+0x140)
        auto hcGetType = reinterpret_cast<EntityGetTypeFn>(*reinterpret_cast<const uint64_t*>(hcVt));
        const uint64_t hcCi = reinterpret_cast<uint64_t>(hcGetType(reinterpret_cast<void*>(hc)));
        const uint16_t hcCid = (hcCi >= 0x10000ULL)
            ? *reinterpret_cast<const uint16_t*>(hcCi + kClassInfoClassIdOffset)
            : 0u;

        if (hcCid >= kSoldierHealthClassIdMin && hcCid <= kSoldierHealthClassIdMax) {
            auto isDeadFn = reinterpret_cast<SoldierHealthFlagFn>(
                *reinterpret_cast<const uint64_t*>(hcVt + kSoldierHealthIsDeadVtableOffset));
            auto isManDownFn = reinterpret_cast<SoldierHealthFlagFn>(
                *reinterpret_cast<const uint64_t*>(hcVt + kSoldierHealthIsManDownVtableOffset));
            if (isDeadFn(reinterpret_cast<void*>(hc))) {
                out->valid = true;
                out->lifeState = static_cast<uint8_t>(PlayerLifeState::Dead);
                return true;
            }
            if (isManDownFn(reinterpret_cast<void*>(hc))) {
                out->valid = true;
                out->lifeState = static_cast<uint8_t>(PlayerLifeState::ManDown);
                return true;
            }
        }

        if (!(hp > 0.0f)) {
            out->valid = true;
            out->lifeState = static_cast<uint8_t>(PlayerLifeState::Dead);
            return true;
        }

        // 若处于敞篷载具/战马/固定炮位，额外检查骑手步兵本身是否被狙杀或倒地
        if (isVehicle && soldier >= 0x10000ULL && soldier != activeEnt) {
            const uint64_t solHc = *reinterpret_cast<const uint64_t*>(soldier + kControllableHealthCompOffset);
            if (solHc >= 0x10000ULL && (solHc & 0x7ULL) == 0) {
                const uint64_t solHcVt = *reinterpret_cast<const uint64_t*>(solHc);
                if (solHcVt >= 0x10000ULL && (solHcVt & 0x7ULL) == 0) {
                    auto solHealthFn = reinterpret_cast<HealthCompHealthFn>(
                        *reinterpret_cast<const uint64_t*>(solHcVt + kHealthCompHealthVtableOffset));
                    const float solHp = solHealthFn(reinterpret_cast<void*>(solHc));
                    auto solHcType = reinterpret_cast<EntityGetTypeFn>(*reinterpret_cast<const uint64_t*>(solHcVt));
                    const uint64_t solHcCi = reinterpret_cast<uint64_t>(solHcType(reinterpret_cast<void*>(solHc)));
                    const uint16_t solHcCid = (solHcCi >= 0x10000ULL)
                        ? *reinterpret_cast<const uint16_t*>(solHcCi + kClassInfoClassIdOffset)
                        : 0u;
                    if (solHcCid >= kSoldierHealthClassIdMin && solHcCid <= kSoldierHealthClassIdMax) {
                        auto solIsDead = reinterpret_cast<SoldierHealthFlagFn>(
                            *reinterpret_cast<const uint64_t*>(solHcVt + kSoldierHealthIsDeadVtableOffset));
                        auto solIsManDown = reinterpret_cast<SoldierHealthFlagFn>(
                            *reinterpret_cast<const uint64_t*>(solHcVt + kSoldierHealthIsManDownVtableOffset));
                        if (solIsDead(reinterpret_cast<void*>(solHc))) {
                            out->valid = true;
                            out->lifeState = static_cast<uint8_t>(PlayerLifeState::Dead);
                            return true;
                        }
                        if (solIsManDown(reinterpret_cast<void*>(solHc))) {
                            out->valid = true;
                            out->lifeState = static_cast<uint8_t>(PlayerLifeState::ManDown);
                            return true;
                        }
                    }
                    if (!(solHp > 0.0f)) {
                        out->valid = true;
                        out->lifeState = static_cast<uint8_t>(PlayerLifeState::Dead);
                        return true;
                    }
                }
            }
        }

        out->valid = true;
        out->lifeState = static_cast<uint8_t>(
            isVehicle ? PlayerLifeState::AliveVehicle : PlayerLifeState::AliveInfantry);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out->valid = false;
        return false;
    }
}

void PollPlayerRealStateOnGameThread(uint64_t curPresent) {
    if (!g_playerStateVerified.load(std::memory_order_acquire) || g_exeBase == 0) {
        return;
    }
    if (curPresent == g_lastPlayerPollPresent) {
        return;
    }
    g_lastPlayerPollPresent = curPresent;

    RawPlayerPollResult raw{};
    if (!TrySamplePlayerStateSEH(g_exeBase, &raw) || !raw.valid) {
        return;
    }
    g_latestLocalPlayerPtr.store(raw.localPlayerPtr, std::memory_order_release);

    PlayerRealState ps{};
    ps.valid = true;
    ps.lifeState = static_cast<PlayerLifeState>(raw.lifeState);
    ps.entityPtr = raw.entityPtr;
    ps.soldierPtr = raw.soldierPtr;
    ps.health = raw.health;
    ps.sampleTimeMs = Logger::NowMs();

    {
        std::lock_guard<std::mutex> lock(g_playerStateMutex);
        g_latestPlayerState = ps;
    }

    if (ps.lifeState != g_lastLoggedLifeState) {
        g_lastLoggedLifeState = ps.lifeState;
        LOG_INFO("PlayerState: life=%u ent=0x%llX sol=0x%llX hp=%.1f",
                 static_cast<unsigned>(ps.lifeState),
                 static_cast<unsigned long long>(ps.entityPtr),
                 static_cast<unsigned long long>(ps.soldierPtr),
                 ps.health);
    }
}

struct ScopedCamHookCounter {
    ScopedCamHookCounter() { g_inHookCount.fetch_add(1, std::memory_order_acq_rel); }
    ~ScopedCamHookCounter() { g_inHookCount.fetch_sub(1, std::memory_order_acq_rel); }
};

bool IsReadableRange(uint64_t addr, size_t size) {
    if (addr < 0x10000ULL || size == 0) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    if ((mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
        return false;
    }
    const uint64_t regionEnd = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    return addr + size <= regionEnd;
}

bool IsWritableRange(uint64_t addr, size_t size) {
    if (addr < 0x10000ULL || size == 0) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    constexpr DWORD kWritableProtect =
        PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & kWritableProtect) == 0 || (mbi.Protect & PAGE_GUARD) != 0) {
        return false;
    }
    const uint64_t regionEnd = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    return addr + size <= regionEnd;
}

bool SafeReadU64(uint64_t addr, uint64_t& out) {
    if ((addr & 0x7ULL) != 0 || !IsReadableRange(addr, sizeof(out))) {
        return false;
    }
    SIZE_T read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), &out, sizeof(out), &read) &&
           read == sizeof(out);
}

bool SafeReadU32(uint64_t addr, uint32_t& out) {
    if ((addr & 0x3ULL) != 0 || !IsReadableRange(addr, sizeof(out))) {
        return false;
    }
    SIZE_T read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), &out, sizeof(out), &read) &&
           read == sizeof(out);
}

bool SafeWriteU32(uint64_t addr, uint32_t val) {
    if ((addr & 0x3ULL) != 0 || !IsWritableRange(addr, sizeof(val))) {
        return false;
    }
    SIZE_T written = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<LPVOID>(addr), &val, sizeof(val), &written) &&
           written == sizeof(val);
}

void UpdateTaaOverride() {
    if (g_exeBase == 0) {
        return;
    }
    uint64_t wrSettings = 0;
    if (!SafeReadU64(g_exeBase + kWorldRenderSettingsRva, wrSettings) ||
        wrSettings < 0x10000ULL || (wrSettings & 0x7ULL) != 0) {
        return;
    }

    const uint64_t aaAddr = wrSettings + kPostProcessAAModeOffset;
    uint32_t curMode = 0;
    if (!SafeReadU32(aaAddr, curMode)) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_taaMutex);
    if (wrSettings != g_lastWrSettingsPtr) {
        g_lastWrSettingsPtr = wrSettings;
        g_hasOrigAaMode = false;
    }
    if (!g_hasOrigAaMode) {
        g_origAaMode = curMode;
        g_hasOrigAaMode = true;
    }

    const bool shouldDisable =
        g_disableTaa.load(std::memory_order_acquire) &&
        g_stereoActive.load(std::memory_order_acquire) &&
        !g_shuttingDown.load(std::memory_order_acquire);
    const uint32_t targetMode = shouldDisable ? 0u : g_origAaMode;

    if (curMode != targetMode) {
        if (SafeWriteU32(aaAddr, targetMode)) {
            LOG_INFO("CameraHook: WorldRenderSettings+0x%X AA mode %u -> %u",
                     kPostProcessAAModeOffset, curMode, targetMode);
        }
    }
}

void WriteMat4(uint8_t* rvBase, uint32_t offset, const Mat4& mat) {
    std::memcpy(rvBase + offset, mat.m, sizeof(mat.m));
}

void ReadMat4(const uint8_t* rvBase, uint32_t offset, Mat4& out) {
    std::memcpy(out.m, rvBase + offset, sizeof(out.m));
}

float Dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

void EnsureFrameLatchedLocked(uint64_t curPresent) {
    if (curPresent == g_latchedPresentFrame && g_latchedHead.valid) {
        return;
    }
    StereoHeadSample head{};
    if (!OpenXRBridge::Instance().GetLatestHeadSample(head) || !head.valid) {
        g_latchedHead.valid = false;
        return;
    }

    if (g_latchedHead.valid) {
        g_prevLatchedHead = g_latchedHead;
        g_prevLatchedEye = g_latchedEye;
        g_prevLatchedErrYaw = g_latchedErrYaw;
        g_prevLatchedErrPitch = g_latchedErrPitch;
        g_prevLatchedHmdRoll = g_latchedHmdRoll;
        g_hasPrevLatched = true;
    }

    g_latchedPresentFrame = curPresent;
    const bool afrStereo = g_afrStereo.load(std::memory_order_relaxed);
    g_latchedEye = afrStereo
        ? static_cast<int>(g_eyeParity.fetch_add(1, std::memory_order_relaxed) & 1u)
        : 0;
    g_latchedHead = head;
    g_camUpdateCount.fetch_add(1, std::memory_order_relaxed);

    const bool overrideFov = g_overrideFov.load(std::memory_order_relaxed);
    const float fovDeg = g_stereoFovDeg.load(std::memory_order_relaxed);
    const float projScale = g_projectionFovScale.load(std::memory_order_relaxed);
    const float baseFovY = g_hasMainRv ? g_unpatchedMain.fovY : 1.35f;

    StereoFov gameFov{}, xrFov{};
    ComputeStereoFovForDegrees(head.eyeFov[g_latchedEye], fovDeg, baseFovY, gameFov, xrFov);
    xrFov = ScaleStereoFov(xrFov, projScale);

    RenderedEyeSample sample{};
    sample.eyeIndex = g_latchedEye;
    sample.pose = head.rawPose[g_latchedEye];
    sample.midPos = head.rawMidPos;
    sample.fov = overrideFov
        ? XrFovf{xrFov.angleLeft, xrFov.angleRight, xrFov.angleUp, xrFov.angleDown}
        : head.rawFov[g_latchedEye];
    sample.seq = g_eyeSeq.fetch_add(1, std::memory_order_relaxed) + 1;
    OpenXRBridge::Instance().PushRenderedEyeSample(sample);
}

Mat4 ApplyLatchedStereoPatch(
    uint8_t* rv,
    const Mat4& baseTransform,
    const Mat4& baseProj,
    float unpatchedBaseFovY,
    const StereoHeadSample& head,
    int eye,
    bool headAim,
    float errYaw,
    float errPitch,
    float hmdRoll) {
    const float ipd = g_afrStereo.load(std::memory_order_relaxed)
        ? g_ipd.load(std::memory_order_relaxed)
        : 0.0f;
    const float fovDeg = g_stereoFovDeg.load(std::memory_order_relaxed);
    const bool use6DoF = g_enable6DoF.load(std::memory_order_relaxed);
    const bool overrideFov = g_overrideFov.load(std::memory_order_relaxed);

    Mat4 eyeTransform = headAim
        ? ComposeHeadAimEyeTransform(
              baseTransform, errYaw, errPitch, hmdRoll, head.eyePos[eye], eye, ipd, use6DoF)
        : ComposeEyeTransform(
              baseTransform, head.eyeOri[eye], head.eyePos[eye], eye, ipd, use6DoF);

    const Mat4 eyeView = RigidInverseRowMajor(eyeTransform);
    const Mat4 eyeViewTranspose = TransposeMat4(eyeView);
    Mat4 eyeViewInv = eyeTransform;
    eyeViewInv.m[15] = 1.0f;
    const Mat4 eyeViewAtOrigin = MakeViewAtOrigin(eyeView);

    StereoFov gameFov{}, xrFov{};
    ComputeStereoFovForDegrees(head.eyeFov[eye], fovDeg, unpatchedBaseFovY, gameFov, xrFov);

    // Stage B v2: 仅在 6DoF 自由控枪模式 (!headAim) 下压低近裁剪面（默认 0.03m），头瞄模式保持纯 Stage A
    float projM10 = baseProj.m[10];
    float projM14 = baseProj.m[14];
    const float origNear = *reinterpret_cast<const float*>(rv + kNearPlaneOffset);
    const float origFar = *reinterpret_cast<const float*>(rv + kFarPlaneOffset);
    const float targetNear = g_vrNearPlane.load(std::memory_order_relaxed);
    if (!headAim && overrideFov && targetNear >= 0.015f && targetNear < origNear && origFar > 10.0f) {
        const float denom = origFar - targetNear;
        const float newM10 = targetNear / denom;
        const float newM14 = (targetNear * origFar) / denom;
        projM10 = (projM10 < 0.0f) ? -newM10 : newM10;
        projM14 = (projM14 < 0.0f) ? -newM14 : newM14;
        *reinterpret_cast<float*>(rv + kNearPlaneOffset) = targetNear;
    }

    const Mat4 eyeProj = overrideFov
        ? BuildReverseZAsymmetricProj(
              gameFov, projM10, baseProj.m[11], projM14, baseProj.m[15])
        : baseProj;

    const Mat4 eyeProjTranspose = TransposeMat4(eyeProj);
    const Mat4 eyeProjInv = InverseReverseZProj(eyeProj);
    const Mat4 eyeViewProj = MultiplyMat4(eyeView, eyeProj);
    const Mat4 eyeViewProjTranspose = TransposeMat4(eyeViewProj);
    const Mat4 eyeViewProjInv = MultiplyMat4(eyeProjInv, eyeViewInv);

    WriteMat4(rv, kTransformOffset, eyeTransform);
    WriteMat4(rv, kViewMatrixOffset, eyeView);
    WriteMat4(rv, kViewMatrixTransposeOffset, eyeViewTranspose);
    WriteMat4(rv, kViewInvOffset, eyeViewInv);
    WriteMat4(rv, kProjMatrixOffset, eyeProj);
    WriteMat4(rv, kViewAtOriginOffset, eyeViewAtOrigin);
    WriteMat4(rv, kProjMatrixTransposeOffset, eyeProjTranspose);
    WriteMat4(rv, kProjMatrixInverseOffset, eyeProjInv);
    WriteMat4(rv, kViewProjOffset, eyeViewProj);
    WriteMat4(rv, kViewProjTransposeOffset, eyeViewProjTranspose);
    WriteMat4(rv, kViewProjInverseOffset, eyeViewProjInv);

    if (overrideFov) {
        const float fovY = gameFov.angleUp - gameFov.angleDown;
        const float fovX = gameFov.angleRight - gameFov.angleLeft;
        const float tanH = std::tan(gameFov.angleUp) - std::tan(gameFov.angleDown);
        const float tanW = std::tan(gameFov.angleRight) - std::tan(gameFov.angleLeft);
        if (fovY > 0.05f && tanH > 1e-4f) {
            *reinterpret_cast<float*>(rv + kFovYOffset) = fovY;
            *reinterpret_cast<float*>(rv + kFovXOffset) = fovX;
            *reinterpret_cast<float*>(rv + kAspectOffset) = tanW / tanH;
        }
    }

    *reinterpret_cast<uint8_t*>(rv + kFrustumUseFovFlagOffset) = 0;
    *reinterpret_cast<uint32_t*>(rv + kDirtyFlagsOffset) &= ~3u;
    return eyeTransform;
}

bool TryPatchFpLocalCamSEH(uint8_t* rv, const WeaponVrPose& wp, float worldFovYRad) {
    __try {
        Mat4 fpLocalCam{};
        ReadMat4(rv, kViewParamsFpLocalCamOffset, fpLocalCam);
        const Mat4 patchedFpCam = WeaponVrSolver::ComputeFpLocalCamPatch(fpLocalCam, wp, worldFovYRad);
        WriteMat4(rv, kViewParamsFpLocalCamOffset, patchedFpCam);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Stage B v3.2: 当 1P 骨架 2-Bone Arm IK 处于激活状态时，对前景相机 (ViewParams + 0xF90)：
// 1. 叠加左右眼立体位姿 (HMD 旋转 + 6DoF 平移 + ±IPD/2 眼距)，使 1P 枪械与双臂具备真实 3D 立体纵深；
// 2. 通过精确的非对称视锥切变 Row0 = g_x*(eyeR + cx*eyeZ)、Row1 = g_y*(eyeU + cy*eyeZ)，
//    将寒霜前景 45° 对称投影精确匹配到 OpenXR 左右眼非对称视锥 (tanL/tanR/tanU/tanD)，
//    彻底消除近距离举枪铁瞄时的斗鸡眼/左右眼重影分离！
bool TryPatchFpLocalCamStereoLifeSizeSEH(
    uint8_t* rv,
    const StereoHeadSample& head,
    int eye,
    float ipd,
    bool use6DoF,
    const StereoFov& gameFov,
    float rvAspect) {
    __try {
        Mat4 fpLocalCam{};
        ReadMat4(rv, kViewParamsFpLocalCamOffset, fpLocalCam);
        Mat4 stereoFp = ComposeEyeTransform(
            fpLocalCam, head.eyeOri[eye], head.eyePos[eye], eye, ipd, use6DoF);

        const float tanL = std::tan(gameFov.angleLeft);
        const float tanR = std::tan(gameFov.angleRight);
        const float tanU = std::tan(gameFov.angleUp);
        const float tanD = std::tan(gameFov.angleDown);
        const float w = tanR - tanL;
        const float h = tanU - tanD;
        if (w <= 0.1f || h <= 0.1f || rvAspect <= 0.1f) {
            return false;
        }

        // BF1 默认 1P 前景垂直 FOV 约为 55°~58°（高于 BF4 战役的 45°），用 0.56 校准可恢复正常真实枪身大小，
        // 同时保留精确的非对称视锥偏心 (cx, cy)，确保近距离举枪双目自然融合无重影
        constexpr float kTanFgHalf = 0.56f;
        const float gx = std::max(0.25f, std::min(1.40f, (2.0f / w) * rvAspect * kTanFgHalf));
        const float gy = std::max(0.25f, std::min(1.40f, (2.0f / h) * kTanFgHalf));
        const float cx = 0.5f * (tanR + tanL);
        const float cy = 0.5f * (tanU + tanD);

        const float rx = stereoFp.m[0], ry = stereoFp.m[1], rz = stereoFp.m[2];
        const float ux = stereoFp.m[4], uy = stereoFp.m[5], uz = stereoFp.m[6];
        const float zx = stereoFp.m[8], zy = stereoFp.m[9], zz = stereoFp.m[10];

        stereoFp.m[0] = gx * (rx + cx * zx);
        stereoFp.m[1] = gx * (ry + cx * zy);
        stereoFp.m[2] = gx * (rz + cx * zz);

        stereoFp.m[4] = gy * (ux + cy * zx);
        stereoFp.m[5] = gy * (uy + cy * zy);
        stereoFp.m[6] = gy * (uz + cy * zz);

        WriteMat4(rv, kViewParamsFpLocalCamOffset, stereoFp);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool TryReadVtableSEH(void* obj, uint64_t* outVt) {
    *outVt = 0;
    __try {
        *outVt = *reinterpret_cast<const uint64_t*>(obj);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall HookedRenderViewUpdate(void* pRenderView) {
    ScopedCamHookCounter guard;

    if (g_origRenderViewUpdate) {
        g_origRenderViewUpdate(pRenderView);
    }

    if (!pRenderView || g_shuttingDown.load(std::memory_order_acquire)) {
        return;
    }

    uint64_t gameRenderer = 0;
    uint64_t mainRv = 0;
    if (!SafeReadU64(g_exeBase + kGameRendererRva, gameRenderer) ||
        gameRenderer < 0x10000ULL ||
        !SafeReadU64(gameRenderer + kRenderViewOffset, mainRv) ||
        mainRv < 0x10000ULL) {
        std::lock_guard<std::mutex> lock(g_syncMutex);
        g_hasMainRv = false;
        g_unpatchedMain.valid = false;
        return;
    }

    auto* rv = reinterpret_cast<uint8_t*>(pRenderView);
    Mat4 baseTransform{};
    Mat4 baseProj{};
    ReadMat4(rv, kTransformOffset, baseTransform);
    ReadMat4(rv, kProjMatrixOffset, baseProj);

    const float rvFovY = *reinterpret_cast<const float*>(rv + kFovYOffset);
    const float rvNear = *reinterpret_cast<const float*>(rv + kNearPlaneOffset);
    const float rvFar = *reinterpret_cast<const float*>(rv + kFarPlaneOffset);
    const float rvAspect = *reinterpret_cast<const float*>(rv + kAspectOffset);
    const Vec3 rvPos{baseTransform.m[12], baseTransform.m[13], baseTransform.m[14]};
    const Vec3 rvUp{baseTransform.m[4], baseTransform.m[5], baseTransform.m[6]};
    const Vec3 rvFwd{baseTransform.m[8], baseTransform.m[9], baseTransform.m[10]};

    const bool isMainRv = (reinterpret_cast<uint64_t>(pRenderView) == mainRv);
    const bool stereoActive = g_stereoActive.load(std::memory_order_acquire);
    const bool headAim = g_enableHeadAim.load(std::memory_order_relaxed);
    const uint64_t curPresent = GetPresentCallCount();

    if (isMainRv) {
        // 在无锁环境下于游戏线程采样玩家真实状态，避免在持有 g_syncMutex 时调用游戏函数
        PollPlayerRealStateOnGameThread(curPresent);

        constexpr float kRadToDeg = 57.29577951308232f;
        float gameYaw = 0.0f, gamePitch = 0.0f;
        ExtractYawPitchFromBasis(baseTransform, gameYaw, gamePitch);

        StereoHeadSample head{};
        int eye = 0;
        float errYaw = 0.0f, errPitch = 0.0f, hmdRoll = 0.0f;

        {
            std::lock_guard<std::mutex> lock(g_syncMutex);
            if (stereoActive && g_hasLastPatchedMain) {
                const float mdx = baseTransform.m[12] - g_lastPatchedMainTransform.m[12];
                const float mdy = baseTransform.m[13] - g_lastPatchedMainTransform.m[13];
                const float mdz = baseTransform.m[14] - g_lastPatchedMainTransform.m[14];
                const Vec3 mainPatchedFwd{g_lastPatchedMainTransform.m[8],
                                          g_lastPatchedMainTransform.m[9],
                                          g_lastPatchedMainTransform.m[10]};
                const Vec3 mainPatchedUp{g_lastPatchedMainTransform.m[4],
                                         g_lastPatchedMainTransform.m[5],
                                         g_lastPatchedMainTransform.m[6]};
                if (mdx * mdx + mdy * mdy + mdz * mdz < 1e-6f &&
                    Dot3(rvFwd, mainPatchedFwd) > 0.99999f &&
                    Dot3(rvUp, mainPatchedUp) > 0.99999f) {
                    return;
                }
            }

            if (curPresent != g_latchedPresentFrame && g_hasMainRv) {
                g_prevUnpatchedTransform = g_unpatchedMainTransform;
                g_prevUnpatchedProj = g_unpatchedMainProj;
                g_prevUnpatchedFovY = g_unpatchedMain.fovY;
                g_hasPrevUnpatched = true;
            }
            g_hasMainRv = true;
            g_unpatchedMain.valid = true;
            g_unpatchedMain.pos = rvPos;
            g_unpatchedMain.fwd = rvFwd;
            g_unpatchedMain.up = rvUp;
            g_unpatchedMain.fovY = rvFovY;
            g_unpatchedMain.fovYDeg = rvFovY * kRadToDeg;
            g_unpatchedMain.aspect = rvAspect;
            g_unpatchedMain.nearPlane = rvNear;
            g_unpatchedMain.farPlane = rvFar;
            const float clampedFwdY = std::max(-1.0f, std::min(1.0f, rvFwd.y));
            g_unpatchedMain.pitchDeg = std::asin(clampedFwdY) * kRadToDeg;
            g_unpatchedMainTransform = baseTransform;
            g_unpatchedMainProj = baseProj;

            if (!stereoActive) {
                return;
            }

            EnsureFrameLatchedLocked(curPresent);
            if (!g_latchedHead.valid) {
                return;
            }
            head = g_latchedHead;
            eye = g_latchedEye;

            // Compute Head-Aim ONLY on mainRv
            if (headAim) {
                float hmdYaw = 0.0f, hmdPitch = 0.0f;
                ExtractYawPitchRollFromQuat(head.eyeOri[eye], hmdYaw, hmdPitch, hmdRoll);

                if (g_panelOpen.load(std::memory_order_acquire)) {
                    // 修复沉浸模式开设置面板卡顿：停止向游戏转发鼠标转动，但继续实时计算 errYaw/errPitch
                    // 让 3D 渲染相机 72 FPS 顺滑跟随头显转动，彻底消除 OpenXR ATW 画面撕裂与卡顿感
                    const float anchor = g_bodyYawAnchor.load(std::memory_order_acquire);
                    const float targetYaw = WrapAngleRad(anchor + hmdYaw);
                    const float targetPitch = std::max(-1.45f, std::min(1.45f, hmdPitch));
                    errYaw = WrapAngleRad(targetYaw - gameYaw);
                    errPitch = targetPitch - gamePitch;
                    InfantryControls::Instance().SetHeadAimError(0.0f, 0.0f, false);
                } else {
                    bool wasInit = g_anchorInit.load(std::memory_order_acquire);
                    float prevGY = g_prevGameYaw.load(std::memory_order_relaxed);
                    if (!wasInit) {
                        g_bodyYawAnchor.store(WrapAngleRad(gameYaw - hmdYaw), std::memory_order_release);
                        g_anchorInit.store(true, std::memory_order_release);
                        g_prevGameYaw.store(gameYaw, std::memory_order_relaxed);
                        g_anchorJumpCount.store(0, std::memory_order_relaxed);
                    } else if (std::fabs(WrapAngleRad(gameYaw - prevGY)) > 1.2f) {
                        int jumps = g_anchorJumpCount.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (jumps >= 10) {
                            g_bodyYawAnchor.store(WrapAngleRad(gameYaw - hmdYaw), std::memory_order_release);
                            g_prevGameYaw.store(gameYaw, std::memory_order_relaxed);
                            g_anchorJumpCount.store(0, std::memory_order_relaxed);
                        }
                    } else {
                        g_anchorJumpCount.store(0, std::memory_order_relaxed);
                        g_prevGameYaw.store(gameYaw, std::memory_order_relaxed);
                    }

                    const float anchor = g_bodyYawAnchor.load(std::memory_order_acquire);
                    const float targetYaw = WrapAngleRad(anchor + hmdYaw);
                    const float targetPitch = std::max(-1.45f, std::min(1.45f, hmdPitch));
                    errYaw = WrapAngleRad(targetYaw - gameYaw);
                    errPitch = targetPitch - gamePitch;
                    InfantryControls::Instance().SetHeadAimError(errYaw, errPitch, true);
                }
            } else {
                InfantryControls::Instance().SetHeadAimError(0.0f, 0.0f, false);
            }

            g_latchedErrYaw = errYaw;
            g_latchedErrPitch = errPitch;
            g_latchedHmdRoll = hmdRoll;
        }

        UpdateTaaOverride();

        const Mat4 patchedEyeTransform = ApplyLatchedStereoPatch(
            rv, baseTransform, baseProj, rvFovY, head, eye, headAim, errYaw, errPitch, hmdRoll);

        // Stage B v3.2: 仅在「6DoF 自由控枪模式 (!headAim)」下处理 1P 武器前景相机：
        // - 若 1P 骨架 2-Bone Arm IK 已接管双臂与 Wep_Root，对前景相机叠加左右眼立体位姿 + 非对称视锥切变 + 1:1 物理尺寸；
        // - 否则退回前景相机 6DoF 兜底（兼容无 Wep_Root 的特殊道具/载具）
        if (!headAim) {
            bool onFoot3D = false;
            const WeaponVrPose wp = WeaponVrHook::Instance().GetLatestPose(onFoot3D);
            if (onFoot3D) {
                const float appliedFovY = *reinterpret_cast<const float*>(rv + kFovYOffset);
                const float ipd = g_afrStereo.load(std::memory_order_relaxed)
                    ? g_ipd.load(std::memory_order_relaxed)
                    : 0.0f;
                const bool use6DoF = g_enable6DoF.load(std::memory_order_relaxed);
                if (SkeletonIkHook::Instance().IsSkeletonIkActive()) {
                    StereoFov gameFov{}, xrFov{};
                    ComputeStereoFovForDegrees(
                        head.eyeFov[eye],
                        g_stereoFovDeg.load(std::memory_order_relaxed),
                        rvFovY,
                        gameFov,
                        xrFov);
                    TryPatchFpLocalCamStereoLifeSizeSEH(rv, head, eye, ipd, use6DoF, gameFov, rvAspect);
                } else if (wp.valid) {
                    TryPatchFpLocalCamSEH(rv, wp, appliedFovY);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_syncMutex);
            g_lastPatchedMainTransform = patchedEyeTransform;
            g_hasLastPatchedMain = true;
            g_lastPatchedEyeTransform = patchedEyeTransform;
            g_hasLastPatchedEye = true;
        }
        return;
    }

    if (!stereoActive) {
        return;
    }

    // Strict perspective Reverse-Z + unpatched mainRv orientation/FOV filter
    if (std::fabs(baseProj.m[15]) > 1e-4f || rvFar < 1000.0f || rvFovY <= 0.05f) {
        return;
    }

    StereoHeadSample head{};
    int eye = 0;
    float baseFovY = rvFovY;
    float errYaw = 0.0f, errPitch = 0.0f, hmdRoll = 0.0f;
    {
        std::lock_guard<std::mutex> lock(g_syncMutex);
        if (!g_hasMainRv) {
            return;
        }
        if (g_hasLastPatchedEye) {
            const float edx = baseTransform.m[12] - g_lastPatchedEyeTransform.m[12];
            const float edy = baseTransform.m[13] - g_lastPatchedEyeTransform.m[13];
            const float edz = baseTransform.m[14] - g_lastPatchedEyeTransform.m[14];
            const Vec3 eyeFwd{g_lastPatchedEyeTransform.m[8],
                              g_lastPatchedEyeTransform.m[9],
                              g_lastPatchedEyeTransform.m[10]};
            if (edx * edx + edy * edy + edz * edz < 1e-6f && Dot3(rvFwd, eyeFwd) > 0.99999f) {
                return;
            }
        }
        const float dx = rvPos.x - g_unpatchedMain.pos.x;
        const float dy = rvPos.y - g_unpatchedMain.pos.y;
        const float dz = rvPos.z - g_unpatchedMain.pos.z;
        const float distSq = dx * dx + dy * dy + dz * dz;

        if (distSq >= 0.01f ||
            std::fabs(rvFovY - g_unpatchedMain.fovY) >= 0.01f ||
            std::fabs(rvAspect - g_unpatchedMain.aspect) >= 0.01f) {
            return;
        }

        EnsureFrameLatchedLocked(curPresent);
        if (!g_latchedHead.valid) {
            return;
        }
        head = g_latchedHead;
        eye = g_latchedEye;
        baseFovY = g_unpatchedMain.fovY;
        errYaw = g_latchedErrYaw;
        errPitch = g_latchedErrPitch;
        hmdRoll = g_latchedHmdRoll;
    }

    ApplyLatchedStereoPatch(
        rv, baseTransform, baseProj, baseFovY, head, eye, headAim, errYaw, errPitch, hmdRoll);
}

void* __fastcall HookedRenderViewOpEq(void* dst, const void* src) {
    ScopedCamHookCounter guard;
    void* ret = g_origRenderViewOpEq ? g_origRenderViewOpEq(dst, src) : dst;

    if (!dst || g_shuttingDown.load(std::memory_order_acquire) ||
        !g_stereoActive.load(std::memory_order_acquire)) {
        return ret;
    }

    const uint64_t retAddr = reinterpret_cast<uint64_t>(_ReturnAddress());
    const bool isRv0 = (retAddr == g_exeBase + kWorldRendererRv0RetRva);
    const bool isPrevRv = (retAddr == g_exeBase + kWorldRendererPrevRvRetRva);
    if (!isRv0 && !isPrevRv) {
        return ret;
    }

    auto* rv = reinterpret_cast<uint8_t*>(dst);
    Mat4 baseTransform{};
    Mat4 baseProj{};
    ReadMat4(rv, kTransformOffset, baseTransform);
    ReadMat4(rv, kProjMatrixOffset, baseProj);

    const float rvFovY = *reinterpret_cast<const float*>(rv + kFovYOffset);
    const float rvFar = *reinterpret_cast<const float*>(rv + kFarPlaneOffset);
    if (std::fabs(baseProj.m[15]) > 1e-4f || rvFar < 1000.0f || rvFovY <= 0.05f) {
        return ret;
    }

    const bool headAim = g_enableHeadAim.load(std::memory_order_relaxed);
    const uint64_t dstAddr = reinterpret_cast<uint64_t>(dst);

    StereoHeadSample head{};
    int eye = 0;
    float baseFovY = rvFovY;
    float errYaw = 0.0f, errPitch = 0.0f, hmdRoll = 0.0f;
    Mat4 patchBaseTransform = baseTransform;
    Mat4 patchBaseProj = baseProj;

    {
        std::lock_guard<std::mutex> lock(g_syncMutex);
        if (!g_hasMainRv || !g_latchedHead.valid) {
            return ret;
        }
        head = g_latchedHead;
        eye = g_latchedEye;
        errYaw = g_latchedErrYaw;
        errPitch = g_latchedErrPitch;
        hmdRoll = g_latchedHmdRoll;

        if (isRv0) {
            if (g_worldRendererRv0Ptr != dstAddr) {
                g_worldRendererRv0Ptr = dstAddr;
                LOG_INFO("CameraHook: WorldRenderer rv0 slot = 0x%llX",
                         static_cast<unsigned long long>(dstAddr));
            }
            if (g_hasLastPatchedEye) {
                const float dx = baseTransform.m[12] - g_lastPatchedEyeTransform.m[12];
                const float dy = baseTransform.m[13] - g_lastPatchedEyeTransform.m[13];
                const float dz = baseTransform.m[14] - g_lastPatchedEyeTransform.m[14];
                const Vec3 dstFwd{baseTransform.m[8], baseTransform.m[9], baseTransform.m[10]};
                const Vec3 eyeFwd{g_lastPatchedEyeTransform.m[8],
                                  g_lastPatchedEyeTransform.m[9],
                                  g_lastPatchedEyeTransform.m[10]};
                if (dx * dx + dy * dy + dz * dz < 1e-6f && Dot3(dstFwd, eyeFwd) > 0.99999f) {
                    return ret;
                }
            }
            baseFovY = g_unpatchedMain.fovY;
        } else {
            if (g_worldRendererRv0Ptr != 0 && dstAddr != g_worldRendererRv0Ptr + 0x520u) {
                return ret;
            }
            if (g_hasPrevUnpatched) {
                patchBaseTransform = g_prevUnpatchedTransform;
                patchBaseProj = g_prevUnpatchedProj;
                baseFovY = g_prevUnpatchedFovY;
            } else {
                patchBaseTransform = g_unpatchedMainTransform;
                patchBaseProj = g_unpatchedMainProj;
                baseFovY = g_unpatchedMain.fovY;
            }
            // Keep current eye's latched head/eye/errYaw/errPitch/hmdRoll for prevRv
            // so motion vectors compare same-eye transforms instead of opposite AFR eyes.
        }
    }

    ApplyLatchedStereoPatch(
        rv, patchBaseTransform, patchBaseProj, baseFovY, head, eye, headAim, errYaw, errPitch, hmdRoll);
    return ret;
}

void __fastcall HookedHudSafeAreaApply(void* hudObj, float dt) {
    ScopedCamHookCounter guard;
    if (hudObj && !g_shuttingDown.load(std::memory_order_acquire)) {
        const uint64_t addr = reinterpret_cast<uint64_t>(hudObj);
        if (addr >= 0x10000ULL && (addr & 0x7ULL) == 0) {
            void* prev = g_hudSafeAreaObj.exchange(hudObj, std::memory_order_release);
            if (prev != hudObj) {
                LOG_INFO("CameraHook: captured HUD safe area object 0x%llX",
                         static_cast<unsigned long long>(addr));
            }
        }
    }
    if (g_origHudSafeAreaApply) {
        g_origHudSafeAreaApply(hudObj, dt);
    }
}

float __fastcall HookedGetFloatProfileOption(void* set, const char* name, float defaultVal) {
    ScopedCamHookCounter guard;
    float ret = g_origGetFloatProfileOption
        ? g_origGetFloatProfileOption(set, name, defaultVal)
        : defaultVal;
    if (name != nullptr &&
        reinterpret_cast<uintptr_t>(name) >= 0x10000ULL &&
        !g_shuttingDown.load(std::memory_order_acquire)) {
        const bool inProjection = g_stereoActive.load(std::memory_order_acquire);
        if (std::strcmp(name, "ScreenSafeAreaWidth") == 0) {
            return inProjection ? g_hudSafeAreaWidth.load(std::memory_order_acquire) : 1.0f;
        }
        if (std::strcmp(name, "ScreenSafeAreaHeight") == 0) {
            return inProjection ? g_hudSafeAreaHeight.load(std::memory_order_acquire) : 1.0f;
        }
    }
    return ret;
}

// Stage B v3: 在 6DoF 自由控枪模式 (!headAim) 且步兵 3D 状态下跳过 2D 屏幕中心准星渲染，消除挡视野问题；
// 切回「头瞄模式 (HeadAim=ON)」、载具或巨幕模式时自动恢复原版准星显示
void __fastcall HookedUIWidgetRender(void* widget, void* a2, void* a3, void* a4) {
    ScopedCamHookCounter guard;
    if (widget &&
        !g_shuttingDown.load(std::memory_order_acquire) &&
        g_stereoActive.load(std::memory_order_acquire) &&
        !g_enableHeadAim.load(std::memory_order_relaxed)) {
        bool onFoot3D = false;
        (void)WeaponVrHook::Instance().GetLatestPose(onFoot3D);
        if (onFoot3D) {
            uint64_t vt = 0;
            if (TryReadVtableSEH(widget, &vt)) {
                const uint64_t chVt = g_exeBase + kUICrosshairWidgetVtableRva;
                const uint64_t chProjVt = g_exeBase + kBFUICrosshairProjectionWidgetVtableRva;
                if (vt == chVt || vt == chProjVt) {
                    return;
                }
            }
        }
    }
    if (g_origUIWidgetRender) {
        g_origUIWidgetRender(widget, a2, a3, a4);
    }
}

bool InstallPrologueGuardedHook(
    const char* name,
    uint64_t targetAddr,
    const uint8_t* expectedPrologue,
    void* detour,
    void** origOut,
    void** targetOut,
    size_t prologueLen = 16) {
    if (prologueLen > 16) {
        prologueLen = 16;
    }
    uint8_t actualPrologue[16]{};
    SIZE_T read = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(targetAddr), actualPrologue, prologueLen, &read) ||
        read != prologueLen) {
        LOG_ERR("CameraHook: failed to read %s prologue at 0x%llX",
                name, static_cast<unsigned long long>(targetAddr));
        return false;
    }
    if (std::memcmp(actualPrologue, expectedPrologue, prologueLen) != 0) {
        LOG_ERR("CameraHook: %s prologue mismatch at 0x%llX; refusing to hook",
                name, static_cast<unsigned long long>(targetAddr));
        return false;
    }
    void* target = reinterpret_cast<void*>(targetAddr);
    if (MH_CreateHook(target, detour, origOut) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        LOG_ERR("CameraHook: MinHook failed on %s (0x%llX)",
                name, static_cast<unsigned long long>(targetAddr));
        *origOut = nullptr;
        return false;
    }
    *targetOut = target;
    LOG_INFO("CameraHook: installed on %s (0x%llX)",
             name, static_cast<unsigned long long>(targetAddr));
    return true;
}

} // namespace

CameraHook& CameraHook::Instance() {
    static CameraHook* instance = new CameraHook();
    return *instance;
}

void CameraHook::SetConfig(const Config& cfg) {
    g_ipd.store(cfg.ipd, std::memory_order_relaxed);
    g_stereoFovDeg.store(cfg.stereoFovDeg, std::memory_order_relaxed);
    SetProjectionFovScale(cfg.projectionFovScale);
    g_enable6DoF.store(cfg.enable6DoFTranslation, std::memory_order_relaxed);
    g_overrideFov.store(cfg.overrideFOV, std::memory_order_relaxed);
    g_enableHeadAim.store(cfg.enableHeadAim, std::memory_order_relaxed);
    g_afrStereo.store(cfg.afrStereo, std::memory_order_relaxed);
    g_vrNearPlane.store(cfg.vrNearPlane, std::memory_order_relaxed);
}

uint64_t CameraHook::GetLatestLocalPlayerPtr() const {
    return g_latestLocalPlayerPtr.load(std::memory_order_acquire);
}

bool CameraHook::GetLatestPatchedEyeTransform(Mat4& outTransform) const {
    std::lock_guard<std::mutex> lock(g_syncMutex);
    if (!g_hasLastPatchedMain) {
        return false;
    }
    outTransform = g_lastPatchedMainTransform;
    return true;
}

bool CameraHook::GetLatestUnpatchedMainTransform(Mat4& outTransform) const {
    std::lock_guard<std::mutex> lock(g_syncMutex);
    if (!g_hasMainRv) {
        return false;
    }
    outTransform = g_unpatchedMainTransform;
    return true;
}

void CameraHook::SetProjectionFovScale(float scale) {
    if (scale < 0.60f) scale = 0.60f;
    if (scale > 1.00f) scale = 1.00f;
    g_projectionFovScale.store(scale, std::memory_order_relaxed);
}

void CameraHook::SetStereoActive(bool active) {
    bool prev = g_stereoActive.exchange(active, std::memory_order_release);
    if (prev != active) {
        ResetAfrParity();
        UpdateTaaOverride();
    }
}

void CameraHook::SetPanelOpen(bool open) {
    bool prev = g_panelOpen.exchange(open, std::memory_order_acq_rel);
    if (prev == open) {
        return;
    }
    if (open) {
        InfantryControls::Instance().SetHeadAimError(0.0f, 0.0f, false);
    } else {
        // Re-anchor yaw on panel close so looking around in UI does not trigger a catchup burst.
        g_anchorInit.store(false, std::memory_order_release);
        g_anchorJumpCount.store(0, std::memory_order_relaxed);
    }
}

void CameraHook::ResetAfrParity() {
    g_eyeParity.store(0, std::memory_order_release);
    g_anchorInit.store(false, std::memory_order_release);
    g_anchorJumpCount.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(g_syncMutex);
        g_latchedPresentFrame = UINT64_MAX;
        g_latchedHead.valid = false;
        g_hasPrevLatched = false;
        g_prevLatchedHead.valid = false;
        g_hasLastPatchedMain = false;
        g_hasLastPatchedEye = false;
    }
    InfantryControls::Instance().SetHeadAimError(0.0f, 0.0f, false);
    OpenXRBridge::Instance().ClearRenderedEyeQueue();
}

void CameraHook::StepHeadAimAnchor(float deltaYawRad) {
    if (deltaYawRad == 0.0f || !g_anchorInit.load(std::memory_order_acquire)) {
        return;
    }
    float cur = g_bodyYawAnchor.load(std::memory_order_acquire);
    g_bodyYawAnchor.store(WrapAngleRad(cur + deltaYawRad), std::memory_order_release);
}

uint64_t CameraHook::GetCamUpdateCount() const {
    return g_camUpdateCount.load(std::memory_order_relaxed);
}

bool CameraHook::GetUnpatchedMainCamera(UnpatchedCameraState& out) const {
    std::lock_guard<std::mutex> lock(g_syncMutex);
    if (!g_hasMainRv || !g_unpatchedMain.valid) {
        out.valid = false;
        return false;
    }
    out = g_unpatchedMain;
    return true;
}

bool CameraHook::IsPlayerStateSupported() const {
    return g_playerStateVerified.load(std::memory_order_acquire);
}

bool CameraHook::GetLatestPlayerState(PlayerRealState& out) const {
    if (!g_playerStateVerified.load(std::memory_order_acquire)) {
        out.valid = false;
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_playerStateMutex);
        out = g_latestPlayerState;
    }
    const uint64_t nowMs = Logger::NowMs();
    // 若超过 400ms 未触发 RenderView::update（常见于主菜单或切换地图加载黑屏），视为未部署状态
    if (!out.valid || (nowMs > out.sampleTimeMs && (nowMs - out.sampleTimeMs) > 400ULL)) {
        out.valid = true;
        out.lifeState = PlayerLifeState::MenuOrUnspawned;
        out.entityPtr = 0;
        out.soldierPtr = 0;
        out.health = 0.0f;
        out.sampleTimeMs = nowMs;
    }
    return true;
}

bool CameraHook::IsHookInstalled() const {
    return g_hookInstalled.load(std::memory_order_acquire);
}

bool CameraHook::IsStereoActive() const {
    return g_stereoActive.load(std::memory_order_acquire);
}

bool CameraHook::InitAndInstall(const Config& cfg) {
    SetConfig(cfg);
    if (g_hookInstalled.load(std::memory_order_acquire)) {
        return true;
    }

    if (!CameraMonitor::Instance().InitBuildGuard()) {
        LOG_INFO("CameraHook: PE build guard mismatch; RenderView::update hook disabled");
        return false;
    }

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!hExe) {
        return false;
    }
    g_exeBase = reinterpret_cast<uint64_t>(hExe);

    if (!InstallPrologueGuardedHook(
            "RenderView::update",
            g_exeBase + kRenderViewUpdateRva,
            kRenderViewUpdatePrologue,
            reinterpret_cast<void*>(&HookedRenderViewUpdate),
            reinterpret_cast<void**>(&g_origRenderViewUpdate),
            &g_renderViewUpdateTarget)) {
        return false;
    }

    InstallPrologueGuardedHook(
        "RenderView::operator=",
        g_exeBase + kRenderViewOpEqRva,
        kRenderViewOpEqPrologue,
        reinterpret_cast<void*>(&HookedRenderViewOpEq),
        reinterpret_cast<void**>(&g_origRenderViewOpEq),
        &g_renderViewOpEqTarget);

    InstallPrologueGuardedHook(
        "HudSafeAreaApply",
        g_exeBase + kHudSafeAreaApplyRva,
        kHudSafeAreaApplyPrologue,
        reinterpret_cast<void*>(&HookedHudSafeAreaApply),
        reinterpret_cast<void**>(&g_origHudSafeAreaApply),
        &g_hudSafeAreaApplyTarget);

    InstallPrologueGuardedHook(
        "GetFloatProfileOption",
        g_exeBase + kGetFloatProfileOptionRva,
        kGetFloatProfileOptionPrologue,
        reinterpret_cast<void*>(&HookedGetFloatProfileOption),
        reinterpret_cast<void**>(&g_origGetFloatProfileOption),
        &g_getFloatProfileOptionTarget,
        sizeof(kGetFloatProfileOptionPrologue));

    InstallPrologueGuardedHook(
        "UIWidgetEntity::render",
        g_exeBase + kUIWidgetRenderRva,
        kUIWidgetRenderPrologue,
        reinterpret_cast<void*>(&HookedUIWidgetRender),
        reinterpret_cast<void**>(&g_origUIWidgetRender),
        &g_uiWidgetRenderTarget,
        sizeof(kUIWidgetRenderPrologue));

    // 校验 ClientPlayerManager::getLocalPlayer 跳板与函数体前 16 字节序言，确保零误读偏移
    uint8_t thunkActual[5]{};
    uint8_t fnActual[16]{};
    SIZE_T r1 = 0, r2 = 0;
    const bool thunkOk =
        ReadProcessMemory(GetCurrentProcess(),
                          reinterpret_cast<LPCVOID>(g_exeBase + kGetLocalPlayerThunkRva),
                          thunkActual, sizeof(thunkActual), &r1) &&
        r1 == sizeof(thunkActual) &&
        std::memcmp(thunkActual, kGetLocalPlayerThunkBytes, sizeof(thunkActual)) == 0;
    const bool fnOk =
        ReadProcessMemory(GetCurrentProcess(),
                          reinterpret_cast<LPCVOID>(g_exeBase + kGetLocalPlayerRva),
                          fnActual, sizeof(fnActual), &r2) &&
        r2 == sizeof(fnActual) &&
        std::memcmp(fnActual, kGetLocalPlayerPrologue, sizeof(fnActual)) == 0;
    g_playerStateVerified.store(thunkOk && fnOk, std::memory_order_release);
    LOG_INFO("CameraHook: ClientPlayer real-state reader %s (thunk=%d prologue=%d)",
             (thunkOk && fnOk) ? "VERIFIED" : "DISABLED", thunkOk ? 1 : 0, fnOk ? 1 : 0);

    g_shuttingDown.store(false, std::memory_order_release);
    g_hookInstalled.store(true, std::memory_order_release);
    return true;
}

void CameraHook::Shutdown() {
    g_stereoActive.store(false, std::memory_order_release);
    g_shuttingDown.store(true, std::memory_order_release);
    UpdateTaaOverride();

    if (g_renderViewUpdateTarget) {
        MH_DisableHook(g_renderViewUpdateTarget);
    }
    if (g_renderViewOpEqTarget) {
        MH_DisableHook(g_renderViewOpEqTarget);
    }
    if (g_hudSafeAreaApplyTarget) {
        MH_DisableHook(g_hudSafeAreaApplyTarget);
    }
    if (g_getFloatProfileOptionTarget) {
        MH_DisableHook(g_getFloatProfileOptionTarget);
    }
    if (g_uiWidgetRenderTarget) {
        MH_DisableHook(g_uiWidgetRenderTarget);
    }

    while (g_inHookCount.load(std::memory_order_acquire) > 0) {
        Sleep(1);
    }

    if (g_renderViewUpdateTarget) {
        MH_RemoveHook(g_renderViewUpdateTarget);
        g_renderViewUpdateTarget = nullptr;
        g_origRenderViewUpdate = nullptr;
    }
    if (g_renderViewOpEqTarget) {
        MH_RemoveHook(g_renderViewOpEqTarget);
        g_renderViewOpEqTarget = nullptr;
        g_origRenderViewOpEq = nullptr;
    }
    if (g_hudSafeAreaApplyTarget) {
        MH_RemoveHook(g_hudSafeAreaApplyTarget);
        g_hudSafeAreaApplyTarget = nullptr;
        g_origHudSafeAreaApply = nullptr;
    }
    if (g_getFloatProfileOptionTarget) {
        MH_RemoveHook(g_getFloatProfileOptionTarget);
        g_getFloatProfileOptionTarget = nullptr;
        g_origGetFloatProfileOption = nullptr;
    }
    if (g_uiWidgetRenderTarget) {
        MH_RemoveHook(g_uiWidgetRenderTarget);
        g_uiWidgetRenderTarget = nullptr;
        g_origUIWidgetRender = nullptr;
    }

    g_hudSafeAreaObj.store(nullptr, std::memory_order_release);
    if (g_hookInstalled.exchange(false, std::memory_order_release)) {
        LOG_INFO("CameraHook: cleanly removed camera/HUD hooks");
    }
}

void SetTaaDisabled(bool disabled) {
    g_disableTaa.store(disabled, std::memory_order_release);
    UpdateTaaOverride();
}

bool IsTaaDisabled() {
    return g_disableTaa.load(std::memory_order_acquire);
}

void SetHudSafeArea(float width, float height) {
    const float w = std::max(0.50f, std::min(1.00f, width));
    const float h = std::max(0.50f, std::min(1.00f, height));
    g_hudSafeAreaWidth.store(w, std::memory_order_release);
    g_hudSafeAreaHeight.store(h, std::memory_order_release);
}

} // namespace bf1vr
