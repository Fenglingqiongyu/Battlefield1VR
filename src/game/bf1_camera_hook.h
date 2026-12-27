#pragma once

#include "core/config.h"
#include "game/bf1_camera.h"
#include "stereo/stereo_math.h"

namespace bf1vr {

struct UnpatchedCameraState {
    bool valid = false;
    Vec3 pos{};
    Vec3 fwd{};
    Vec3 up{};
    float fovY = 0.0f;
    float fovYDeg = 0.0f;
    float aspect = 0.0f;
    float nearPlane = 0.0f;
    float farPlane = 0.0f;
    float pitchDeg = 0.0f;
};

class CameraHook {
public:
    static CameraHook& Instance();

    /// Installs MinHook on RenderView::update ONLY after PE build guard and exact 16-byte prologue check.
    bool InitAndInstall(const Config& cfg);
    void Shutdown();

    void SetConfig(const Config& cfg);
    void SetProjectionFovScale(float scale);
    void SetStereoActive(bool active);
    void SetPanelOpen(bool open);
    void ResetAfrParity();
    void StepHeadAimAnchor(float deltaYawRad);
    uint64_t GetCamUpdateCount() const;
    bool GetUnpatchedMainCamera(UnpatchedCameraState& out) const;
    bool IsPlayerStateSupported() const;
    bool GetLatestPlayerState(PlayerRealState& out) const;
    /// 返回最近一次采样到的本地 ClientPlayer 指针（供 Stage B WeaponVrHook 校验武器归属）
    uint64_t GetLatestLocalPlayerPtr() const;
    /// 返回最近一次覆写后的主眼世界变换矩阵（供 Stage B 构造真实枪口 shootSpace）
    bool GetLatestPatchedEyeTransform(Mat4& outTransform) const;
    /// 返回最近一次未改写的主相机世界变换矩阵（对齐 1P 骨架 CameraJoint 相机空间 F，无 AFR 眼距抖动）
    bool GetLatestUnpatchedMainTransform(Mat4& outTransform) const;
    bool IsHookInstalled() const;
    bool IsStereoActive() const;

private:
    CameraHook() = default;
    ~CameraHook() = default;
    CameraHook(const CameraHook&) = delete;
    CameraHook& operator=(const CameraHook&) = delete;
};

void SetTaaDisabled(bool disabled);
bool IsTaaDisabled();
void SetHudSafeArea(float width, float height);

} // namespace bf1vr
