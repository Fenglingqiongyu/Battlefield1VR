#pragma once

namespace bf1vr {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

struct Mat4 {
    float m[16]{};
};

struct StereoFov {
    float angleLeft = 0.0f;
    float angleRight = 0.0f;
    float angleUp = 0.0f;
    float angleDown = 0.0f;
};

/// Converts an OpenXR orientation quaternion (+X right, +Y up, -Z forward)
/// into 3x3 row-major basis vectors (Right, Up, Back/+Z).
void QuatToBasisRowMajor(const Quat& q, Vec3& outRight, Vec3& outUp, Vec3& outBack);

/// Composes HMD orientation (and optional 6DoF relative translation) + +/-IPD/2
/// onto a Frostbite row-major RenderView::m_Transform (row3.w = 0).
Mat4 ComposeEyeTransform(
    const Mat4& baseTransform,
    const Quat& hmdOri,
    const Vec3& relHmdPos,
    int eyeIndex,
    float ipdMeters,
    bool enable6DoF);

/// Computes the rigid-body inverse (ViewMatrix) of a row-major camera world transform.
/// Preserves row3.w = 1.0f on the output ViewMatrix.
Mat4 RigidInverseRowMajor(const Mat4& worldTransform);

/// Returns a row-major transpose of `a`.
Mat4 TransposeMat4(const Mat4& a);

/// Returns row-major matrix product `a * b`.
Mat4 MultiplyMat4(const Mat4& a, const Mat4& b);

/// Builds a Reverse-Z asymmetric projection matrix from OpenXR FOV angles while
/// preserving BF1's z-mapping coefficients (m22, m23, m32, m33).
Mat4 BuildReverseZAsymmetricProj(
    const StereoFov& fov,
    float m22,
    float m23,
    float m32,
    float m33);

/// Computes a ViewMatrix at origin (translation zeroed, row3 = {0,0,0,1}) from a ViewMatrix.
Mat4 MakeViewAtOrigin(const Mat4& viewMatrix);

/// Computes the analytical inverse of a Reverse-Z asymmetric projection matrix.
Mat4 InverseReverseZProj(const Mat4& proj);

/// Scales tangent-space FOV angles by `scale` (clamped [0.60f, 1.00f]): atan(tan(a) * scale).
StereoFov ScaleStereoFov(const StereoFov& raw, float scale);

/// Computes game-side asymmetric FOV (with ADS scope zoom preservation) and OpenXR-safe
/// clamped FOV for a target horizontal FOV in degrees [60..180].
void ComputeStereoFovForDegrees(
    const StereoFov& rawEyeFov,
    float stereoFovDeg,
    float baseFovY,
    StereoFov& outGameFov,
    StereoFov& outXrFov);

/// Wraps an angle in radians into [-pi, pi].
float WrapAngleRad(float angle);

/// Extracts yaw (+left) and pitch (+up) in radians from a Frostbite row-major transform.
void ExtractYawPitchFromBasis(const Mat4& worldTransform, float& outYaw, float& outPitch);

/// Extracts yaw (+left), pitch (+up), and roll from an OpenXR quaternion.
void ExtractYawPitchRollFromQuat(const Quat& q, float& outYaw, float& outPitch, float& outRoll);

/// Composes closed-loop residual (errYaw, errPitch, hmdRoll) + optional 6DoF + +/-IPD/2 onto baseTransform.
Mat4 ComposeHeadAimEyeTransform(
    const Mat4& baseTransform,
    float errYaw,
    float errPitch,
    float hmdRoll,
    const Vec3& relHmdPos,
    int eyeIndex,
    float ipdMeters,
    bool enable6DoF);

} // namespace bf1vr
