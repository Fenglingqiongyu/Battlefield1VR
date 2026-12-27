#pragma once

#include <cstdint>

namespace bf1vr {

// Empirically verified on live bf1.exe (PID=18884) + decrypted PE dump (bf1_mem.exe).
// Strictly read-only Phase 2 constants.

constexpr uint32_t kExpectedPeTimestamp = 0x5B92A7FAu;
constexpr uint32_t kExpectedSizeOfImage = 0x0CD77000u;

constexpr uint32_t kGameRendererRva = 0x039E6D08u;
// Unique .text AOB at RVA 0x04602EF6: "48 83 EC 20 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 06 48 8B 01 FF 50 60"
// (mov rcx, [rip+disp32] at +4, disp32 at +7)

constexpr uint32_t kRenderViewOffset = 0x60u;

// RenderView::update (verified via live DR0 watchpoint + bf1_mem.exe Capstone)
constexpr uint32_t kRenderViewUpdateRva = 0x06986CF0u;
constexpr uint8_t kRenderViewUpdatePrologue[16] = {
    0x48, 0x89, 0xE0, 0x48, 0x89, 0x58, 0x10, 0x57,
    0x48, 0x81, 0xEC, 0x30, 0x01, 0x00, 0x00, 0x0F
};

// RenderView fields (row-major 4x4 float32 matrices / scalars)
constexpr uint32_t kTransformOffset            = 0x040u; // LinearTransform: Right, Up, Forward, Pos (row3.w = 0)
constexpr uint32_t kFovYOffset                 = 0x0E4u; // float, radians
constexpr uint32_t kNearPlaneOffset            = 0x0ECu; // float
constexpr uint32_t kFarPlaneOffset             = 0x0F0u; // float
constexpr uint32_t kAspectOffset               = 0x0F4u; // float
constexpr uint32_t kFrustumUseFovFlagOffset    = 0x110u; // uint8_t (0 = use m_ProjectionMatrix)
constexpr uint32_t kDirtyFlagsOffset           = 0x120u; // uint32_t
constexpr uint32_t kFovXOffset                 = 0x290u; // float, radians
constexpr uint32_t kViewMatrixOffset           = 0x2A0u; // 4x4 rigid inverse of m_Transform
constexpr uint32_t kViewMatrixTransposeOffset  = 0x2E0u; // 4x4 transpose of +0x2A0
constexpr uint32_t kViewInvOffset              = 0x320u; // 4x4 copy of m_Transform with row3.w = 1.0
constexpr uint32_t kProjMatrixOffset           = 0x360u; // 4x4 Reverse-Z ProjectionMatrix
constexpr uint32_t kViewAtOriginOffset         = 0x3A0u; // 4x4 m_ViewMatrix with row3 = {0,0,0,1}
constexpr uint32_t kProjMatrixTransposeOffset  = 0x3E0u; // 4x4 transpose of +0x360
constexpr uint32_t kProjMatrixInverseOffset    = 0x420u; // 4x4 inverse of +0x360
constexpr uint32_t kViewProjOffset             = 0x460u; // 4x4 m_ViewMatrix * m_ProjectionMatrix
constexpr uint32_t kViewProjTransposeOffset    = 0x4A0u; // 4x4 transpose of +0x460
constexpr uint32_t kViewProjInverseOffset      = 0x4E0u; // 4x4 m_ProjMatrixInverse * m_ViewMatrixInverse

// Phase 5E: WorldRenderer::renderViews / RenderView::operator=
constexpr uint32_t kRenderViewOpEqRva = 0x06964B40u;
constexpr uint8_t kRenderViewOpEqPrologue[16] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
    0xEC, 0x20, 0x48, 0x89, 0xD7, 0x48, 0x89, 0xCB
};
constexpr uint32_t kWorldRendererRv0RetRva    = 0x05FBCE44u;
constexpr uint32_t kWorldRendererPrevRvRetRva = 0x05FBCE8Au;

// Phase 5E: WorldRenderSettings / PostProcessAntialiasingMode (0 = None, 8 = TemporalAA)
constexpr uint32_t kWorldRenderSettingsRva  = 0x0380A780u;
constexpr uint32_t kPostProcessAAModeOffset = 0x027Cu;

// Phase 5E: HUD Safe Area (ScreenSafeAreaWidth / ScreenSafeAreaHeight)
constexpr uint32_t kHudSafeAreaApplyRva = 0x06057CE0u;
constexpr uint8_t kHudSafeAreaApplyPrologue[16] = {
    0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x48,
    0xC7, 0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF
};
constexpr uint32_t kHudSafeAreaWidthOffset  = 0x980u;
constexpr uint32_t kHudSafeAreaHeightOffset = 0x984u;
constexpr uint32_t kHudSafeAreaDirtyOffset  = 0x988u;

// Stage A: 玩家真实状态指针链（全部基于 bf1_mem.exe 静态反汇编与交叉引用实证）
// ClientGameContext 单例指针 [exeBase + 0x037F7758] -> +0x68 为 ClientPlayerManager*
constexpr uint32_t kClientGameContextRva      = 0x037F7758u;
constexpr uint32_t kClientPlayerManagerOffset = 0x68u;

// ClientPlayerManager::getLocalPlayer(pm, 0)：.link 跳板 0x00B7BA60 -> .xcode 实体 0x05DEBB50
constexpr uint32_t kGetLocalPlayerThunkRva = 0x00B7BA60u;
constexpr uint8_t kGetLocalPlayerThunkBytes[5] = {
    0xE9, 0xEB, 0x00, 0x27, 0x05
};
constexpr uint32_t kGetLocalPlayerRva = 0x05DEBB50u;
constexpr uint8_t kGetLocalPlayerPrologue[16] = {
    0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44,
    0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF, 0x48, 0x89
};

// ClientPlayer 受控步兵/载具实体偏移（由 0x145DE1E20 / 0x145E548F0 / 0x145DF16A0 验证）
constexpr uint32_t kPlayerSoldierWeakPtrOffset         = 0x1D28u; // WeakPtr<ClientSoldierEntity> (*tok - 8)
constexpr uint32_t kPlayerAttachedControllableOffset   = 0x1D38u; // ClientControllableEntity*（所乘载具/战马/巨兽）
constexpr uint32_t kPlayerControlledControllableOffset = 0x1D48u; // ClientControllableEntity*（直接控制的步兵/固定武器）
constexpr uint32_t kPlayerInVehicleFlagOffset          = 0x1DD1u; // bit 0x80 表示当前挂载在载具内

// Frostbite ClassInfo 类型 ID 偏移与受控实体类型范围（getType() 为 vtable[0]）
constexpr uint32_t kClassInfoClassIdOffset   = 0x28u; // uint16_t m_ClassId
constexpr uint16_t kControllableClassIdMin   = 928u;  // ClientControllableEntity
constexpr uint16_t kControllableClassIdMax   = 931u;  // ClientVehicleEntity
constexpr uint16_t kCharacterClassId         = 929u;  // ClientCharacterEntity
constexpr uint16_t kSoldierClassId           = 930u;  // ClientSoldierEntity
constexpr uint16_t kVehicleClassId           = 931u;  // ClientVehicleEntity

// ClientControllableEntity 生命组件与虚函数表偏移（由 0x14140442B / 0x1405288FE 验证）
constexpr uint32_t kControllableHealthCompOffset        = 0x1D0u; // HealthComponent* m_pHealthComponent
constexpr uint16_t kHealthCompClassIdMin                = 718u;   // HealthComponent
constexpr uint16_t kHealthCompClassIdMax                = 749u;
constexpr uint16_t kSoldierHealthClassIdMin             = 740u;   // ClientSoldierHealthComponent
constexpr uint16_t kSoldierHealthClassIdMax             = 741u;   // BFClientSoldierHealthComponent
constexpr uint32_t kHealthCompHealthVtableOffset        = 0x0F0u; // slot 30: float health() const
constexpr uint32_t kSoldierHealthIsManDownVtableOffset  = 0x140u; // slot 40: bool isManDown() const
constexpr uint32_t kSoldierHealthIsDeadVtableOffset     = 0x148u; // slot 41: bool isDead() const

// ============================================================================
// Stage B: 6DoF 控枪、真实枪口弹道 (shootSpace) 与 VR 铁瞄散布（全部在 bf1_mem.exe 静态实证）
// ============================================================================

// ViewParams ([GameRenderer + 0x60], 步长 0x10F0, 含 3 个 0x520 RenderView = 0xF60)
// 由 0x145ed3f32..0x145ed3fb7 连续 16B SIMD 拷贝实证：
constexpr uint32_t kViewParamsFpLocalCamOffset = 0x0F90u; // 1P 武器前景相机局部 LinearTransform (Right/Up/Fwd/Pos)
constexpr uint32_t kViewParamsFpWorldCamOffset = 0x0FD0u; // 1P 武器前景相机世界 LinearTransform

// ClientWeapon::update (由 0x141aed3d0 及其调用点 0x1413defd4 实证)
// 原型: void __fastcall(ClientWeapon* rcx, const LinearTransform* weaponXf rdx, void* r8,
//                      const LinearTransform* shootSpace r9, float a5, float a6, uint8_t a7, uint8_t a8)
constexpr uint32_t kClientWeaponUpdateRva = 0x01AED3D0u;
constexpr uint8_t kClientWeaponUpdatePrologue[16] = {
    0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x40, 0x18, 0x48,
    0x89, 0x50, 0x10, 0x55, 0x56, 0x57, 0x41, 0x54
};

// ClientWeapon::getShootSpace (vtable[31], 由 0x141ae1310 及 ClientWeapon::fire 0x141ae001d 实证)
constexpr uint32_t kClientWeaponGetShootSpaceRva = 0x01AE1310u;
constexpr uint8_t kClientWeaponGetShootSpacePrologue[16] = {
    0x48, 0x8B, 0xC4, 0x55, 0x56, 0x57, 0x41, 0x56,
    0x41, 0x57, 0x48, 0x8D, 0xA8, 0x18, 0xFF, 0xFF
};

// ServerWeapon::getShootSpace (离线/Marne 本地服务端弹丸发射空间，由 0x141ac90c0 实证)
constexpr uint32_t kServerWeaponGetShootSpaceRva = 0x01AC90C0u;
constexpr uint8_t kServerWeaponGetShootSpacePrologue[16] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
    0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55
};

// ClientWeapon 运行时字段（由 vtable[30]/[31]、0x141aed412、0x141adbd46、0x141aed166 实证）
constexpr uint32_t kClientWeaponFiringDataOffset   = 0x0018u; // WeaponFiringData*
constexpr uint32_t kClientWeaponShootSpaceOffset   = 0x0040u; // Weapon::m_shootSpace (LinearTransform, 64B)
constexpr uint32_t kClientWeaponCamShootOffset     = 0x0300u; // ClientWeapon::m_shootSpace (LinearTransform, 64B)
constexpr uint32_t kClientWeaponOwnerWeakPtrOffset = 0x0360u; // WeakPtr<ClientPlayer> (*tok - 8)

// WeaponFiringData / GunSwayData 反射字段偏移（由 bf1_mem.exe Frostbite TypeInfo 直接导出实证）
constexpr uint32_t kWeaponFiringDataSwayOffset       = 0x0038u; // WeaponFiringData::WeaponSway (GunSwayData*)
constexpr uint32_t kGunSwayStandOffset               = 0x0038u; // GunSwayStandData (size 0xF0: NoZoom +0x00, Zoom +0x78)
constexpr uint32_t kGunSwayStandZoomDelta            = 0x0078u;
constexpr uint32_t kGunSwayCrouchOffset              = 0x0128u; // GunSwayCrouchProneData (size 0x90: NoZoom +0x00, Zoom +0x48)
constexpr uint32_t kGunSwayProneOffset               = 0x01B8u; // GunSwayCrouchProneData (size 0x90: NoZoom +0x00, Zoom +0x48)
constexpr uint32_t kGunSwayCrouchProneZoomDelta      = 0x0048u;
constexpr uint32_t kGunSwayDispBaseOffset            = 0x0000u; // GunSwayDispersionData (6 floats = 24B)
constexpr uint32_t kGunSwayDispMovingOffset          = 0x0018u; // GunSwayDispersionData (6 floats = 24B)
constexpr uint32_t kGunSwayFirstShotNoZoomMultOffset = 0x03CCu; // float FirstShotNoZoomDispersionMultiplier
constexpr uint32_t kGunSwayFirstShotZoomMultOffset   = 0x03D0u; // float FirstShotZoomDispersionMultiplier

// ============================================================================
// Stage B v3: 6DoF 2D 准星隐藏 (UIWidgetEntity::isVisible) 与 1P 骨架 2-Bone Arm IK (ANT)
// 全部由 bf1_mem.exe (TimeDateStamp=0x5B92A7FA) 静态反汇编实证，绝无猜测偏移
// ============================================================================

// UIWidgetEntity::render (vtable slot[35] -> 0x140C421E0，纯 .link 未混淆，BFUIWidgetEntity::slot[35] 尾调用至此)
// 签名: void __fastcall uiWidgetRender(void* widget, void* a2, void* a3, void* a4)
constexpr uint32_t kUIWidgetRenderRva = 0x00C421E0u;
constexpr uint8_t kUIWidgetRenderPrologue[16] = {
    0x4C, 0x8B, 0xDC, 0x55, 0x56, 0x41, 0x54, 0x41,
    0x55, 0x48, 0x8D, 0x6C, 0x24, 0x88, 0x48, 0x81,
};
// 准星 UIWidgetEntity 派生类虚表（均通过 BFUIWidgetEntity::slot[35] 调用 UIWidgetEntity::render）
constexpr uint32_t kUICrosshairWidgetVtableRva           = 0x02D77500u; // UICrosshairWidget
constexpr uint32_t kBFUICrosshairProjectionWidgetVtableRva = 0x02D72E38u; // BFUICrosshairProjectionWidget

// ANT 骨骼 LocalPose -> ModelPose + RenderTransforms 核心转换函数（纯 .link 未混淆）
// 签名: void __fastcall antBuildRenderTransforms(void* ctx, QuatTransform* localPose, QuatTransform* modelPose, void* renderTransforms)
constexpr uint32_t kAntBuildRenderTransformsRva = 0x0091FC00u;
constexpr uint8_t kAntBuildRenderTransformsPrologue[16] = {
    0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41,
    0x56, 0x48, 0x8D, 0x68, 0xA1, 0x48, 0x81, 0xEC,
};
// ANT 骨骼名 FNV-1a 哈希与索引查询函数（均在 0x140bdd899 / 0x145836430 实证）
constexpr uint32_t kAntHashBoneNameRva     = 0x00916A80u; // uint32_t __fastcall(const char* name)
constexpr uint32_t kAntPoseGetBoneIndexRva = 0x00914190u; // int32_t  __fastcall(void* poseObj, uint32_t hash, uint8_t flag)

// antBuildRenderTransforms 上下文 ctx 字段偏移（由 0x1458395A0 与 0x140920167 实证）
constexpr uint32_t kAntCtxPoseObjOffset   = 0x00u; // void* poseObj（直接作为 0x140914190 的 rcx）
constexpr uint32_t kAntCtxHierarchyOffset = 0x08u; // const int32_t* parentIndices
constexpr uint32_t kAntCtxBoneCountOffset = 0x28u; // uint32_t boneCount（由 0x1458395D4 / 0x140920167 实证）

} // namespace bf1vr
