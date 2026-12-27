#pragma once

#include "stereo/stereo_math.h"

#include <cstdint>

namespace bf1vr {

/// PICO / OpenXR 全身追踪标准 24 骨骼节点索引（兼容 XR_BD_body_tracking 与 PICO Motion Tracker）
enum class BodyJointId : uint8_t {
    Pelvis = 0,
    LeftHip,
    RightHip,
    Spine1,
    LeftKnee,
    RightKnee,
    Spine2,
    LeftAnkle,
    RightAnkle,
    Spine3,
    LeftFoot,
    RightFoot,
    Neck,
    LeftCollar,
    RightCollar,
    Head,
    LeftShoulder,
    RightShoulder,
    LeftElbow,
    RightElbow,
    LeftWrist,
    RightWrist,
    LeftHand,
    RightHand,
    Count
};

/// 单个身体追踪节点 6DoF 位姿（OpenXR LOCAL 空间）
struct BodyJointPose {
    bool valid = false;
    Vec3 position{};
    Quat orientation{0.0f, 0.0f, 0.0f, 1.0f};
};

/// PICO 全身追踪单帧快照（预留接口，当前不启用零开销）
struct PicoBodyTrackingFrame {
    bool valid = false;
    uint64_t timestampNs = 0;
    uint32_t validJointMask = 0;
    BodyJointPose joints[static_cast<size_t>(BodyJointId::Count)]{};
};

/// PICO 面部表情与眼动追踪单帧快照（预留 52 维 ARKit/PICO BlendShapes + 凝视方向）
struct PicoFaceTrackingFrame {
    static constexpr size_t kBlendShapeCount = 52;

    bool valid = false;
    uint64_t timestampNs = 0;
    float blendShapes[kBlendShapeCount]{}; // 0.0..1.0 面部表情权重（眼睑、眉毛、嘴型、脸颊等）
    bool eyeGazeValid = false;
    Vec3 leftEyeGazeDir{0.0f, 0.0f, -1.0f};
    Vec3 rightEyeGazeDir{0.0f, 0.0f, -1.0f};
};

/// 后期接入 PICO 面部数据（XR_EXT_face_tracking / PICO Face）与全身追踪（PICO Motion Tracker）的统一扩展接口
class IBodyFaceTrackingProvider {
public:
    virtual ~IBodyFaceTrackingProvider() = default;

    /// 初始化追踪扩展（返回 false 表示设备不支持或未启用）
    virtual bool Init() = 0;
    virtual void Shutdown() = 0;

    virtual bool IsBodyTrackingSupported() const = 0;
    virtual bool IsFaceTrackingSupported() const = 0;

    /// 采样当前帧全身骨骼位姿（OpenXR LOCAL 空间）
    virtual bool PollBodyFrame(uint64_t predictedDisplayTimeNs, PicoBodyTrackingFrame& outFrame) = 0;
    /// 采样当前帧面部 52 维表情与眼动数据
    virtual bool PollFaceFrame(uint64_t predictedDisplayTimeNs, PicoFaceTrackingFrame& outFrame) = 0;
};

/// 默认空实现：零运行时开销，供当前版本占位
class NullBodyFaceTrackingProvider final : public IBodyFaceTrackingProvider {
public:
    bool Init() override { return false; }
    void Shutdown() override {}
    bool IsBodyTrackingSupported() const override { return false; }
    bool IsFaceTrackingSupported() const override { return false; }
    bool PollBodyFrame(uint64_t, PicoBodyTrackingFrame& outFrame) override {
        outFrame = {};
        return false;
    }
    bool PollFaceFrame(uint64_t, PicoFaceTrackingFrame& outFrame) override {
        outFrame = {};
        return false;
    }
};

} // namespace bf1vr
