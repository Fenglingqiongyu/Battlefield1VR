#include "stereo/stereo_math.h"

#include <algorithm>
#include <cmath>

namespace bf1vr {

namespace {

float Dot3(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 CombineBasis(const Vec3& c, const Vec3& bR, const Vec3& bU, const Vec3& bZ) {
    return {
        c.x * bR.x + c.y * bU.x + c.z * bZ.x,
        c.x * bR.y + c.y * bU.y + c.z * bZ.y,
        c.x * bR.z + c.y * bU.z + c.z * bZ.z,
    };
}

} // namespace

void QuatToBasisRowMajor(const Quat& q, Vec3& outRight, Vec3& outUp, Vec3& outBack) {
    float norm = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    float x = (norm > 1e-6f) ? (q.x / norm) : 0.0f;
    float y = (norm > 1e-6f) ? (q.y / norm) : 0.0f;
    float z = (norm > 1e-6f) ? (q.z / norm) : 0.0f;
    float w = (norm > 1e-6f) ? (q.w / norm) : 1.0f;

    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    outRight = {1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy)};
    outUp    = {2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx)};
    outBack  = {2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy)};
}

Mat4 ComposeEyeTransform(
    const Mat4& baseTransform,
    const Quat& hmdOri,
    const Vec3& relHmdPos,
    int eyeIndex,
    float ipdMeters,
    bool enable6DoF) {
    const Vec3 baseR{baseTransform.m[0], baseTransform.m[1], baseTransform.m[2]};
    const Vec3 baseU{baseTransform.m[4], baseTransform.m[5], baseTransform.m[6]};
    const Vec3 baseZ{baseTransform.m[8], baseTransform.m[9], baseTransform.m[10]};
    Vec3 pos{baseTransform.m[12], baseTransform.m[13], baseTransform.m[14]};

    Vec3 hmdR{}, hmdU{}, hmdZ{};
    QuatToBasisRowMajor(hmdOri, hmdR, hmdU, hmdZ);

    const Vec3 eyeR = CombineBasis(hmdR, baseR, baseU, baseZ);
    const Vec3 eyeU = CombineBasis(hmdU, baseR, baseU, baseZ);
    const Vec3 eyeZ = CombineBasis(hmdZ, baseR, baseU, baseZ);

    if (enable6DoF) {
        Vec3 worldDelta = CombineBasis(relHmdPos, baseR, baseU, baseZ);
        pos.x += worldDelta.x;
        pos.y += worldDelta.y;
        pos.z += worldDelta.z;
    }

    const float ipdOffset = (eyeIndex == 0) ? (-0.5f * ipdMeters) : (0.5f * ipdMeters);
    pos.x += eyeR.x * ipdOffset;
    pos.y += eyeR.y * ipdOffset;
    pos.z += eyeR.z * ipdOffset;

    Mat4 out{};
    out.m[0] = eyeR.x; out.m[1] = eyeR.y; out.m[2] = eyeR.z; out.m[3] = 0.0f;
    out.m[4] = eyeU.x; out.m[5] = eyeU.y; out.m[6] = eyeU.z; out.m[7] = 0.0f;
    out.m[8] = eyeZ.x; out.m[9] = eyeZ.y; out.m[10] = eyeZ.z; out.m[11] = 0.0f;
    out.m[12] = pos.x; out.m[13] = pos.y; out.m[14] = pos.z; out.m[15] = baseTransform.m[15];
    return out;
}

Mat4 RigidInverseRowMajor(const Mat4& worldTransform) {
    const Vec3 r{worldTransform.m[0], worldTransform.m[1], worldTransform.m[2]};
    const Vec3 u{worldTransform.m[4], worldTransform.m[5], worldTransform.m[6]};
    const Vec3 z{worldTransform.m[8], worldTransform.m[9], worldTransform.m[10]};
    const Vec3 p{worldTransform.m[12], worldTransform.m[13], worldTransform.m[14]};

    Mat4 v{};
    v.m[0] = r.x;  v.m[1] = u.x;  v.m[2] = z.x;  v.m[3] = 0.0f;
    v.m[4] = r.y;  v.m[5] = u.y;  v.m[6] = z.y;  v.m[7] = 0.0f;
    v.m[8] = r.z;  v.m[9] = u.z;  v.m[10] = z.z; v.m[11] = 0.0f;
    v.m[12] = -Dot3(p, r);
    v.m[13] = -Dot3(p, u);
    v.m[14] = -Dot3(p, z);
    v.m[15] = 1.0f;
    return v;
}

Mat4 TransposeMat4(const Mat4& a) {
    Mat4 t{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            t.m[c * 4 + r] = a.m[r * 4 + c];
        }
    }
    return t;
}

Mat4 MultiplyMat4(const Mat4& a, const Mat4& b) {
    Mat4 out{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[r * 4 + k] * b.m[k * 4 + c];
            }
            out.m[r * 4 + c] = sum;
        }
    }
    return out;
}

Mat4 BuildReverseZAsymmetricProj(
    const StereoFov& fov,
    float m22,
    float m23,
    float m32,
    float m33) {
    const float tanL = std::tan(fov.angleLeft);
    const float tanR = std::tan(fov.angleRight);
    const float tanU = std::tan(fov.angleUp);
    const float tanD = std::tan(fov.angleDown);

    const float w = tanR - tanL;
    const float h = tanU - tanD;

    Mat4 p{};
    p.m[0] = (std::fabs(w) > 1e-6f) ? (2.0f / w) : 1.0f;
    p.m[5] = (std::fabs(h) > 1e-6f) ? (2.0f / h) : 1.0f;
    p.m[8] = (std::fabs(w) > 1e-6f) ? ((tanR + tanL) / w) : 0.0f;
    p.m[9] = (std::fabs(h) > 1e-6f) ? ((tanU + tanD) / h) : 0.0f;
    p.m[10] = m22;
    p.m[11] = m23;
    p.m[14] = m32;
    p.m[15] = m33;
    return p;
}

Mat4 MakeViewAtOrigin(const Mat4& viewMatrix) {
    Mat4 v = viewMatrix;
    v.m[12] = 0.0f;
    v.m[13] = 0.0f;
    v.m[14] = 0.0f;
    v.m[15] = 1.0f;
    return v;
}

Mat4 InverseReverseZProj(const Mat4& proj) {
    const float m00 = proj.m[0];
    const float m11 = proj.m[5];
    const float m20 = proj.m[8];
    const float m21 = proj.m[9];
    const float m22 = proj.m[10];
    const float m23 = proj.m[11];
    const float m32 = proj.m[14];
    const float m33 = proj.m[15];

    const float det = m22 * m33 - m23 * m32;
    Mat4 inv{};
    if (std::fabs(m00) < 1e-8f || std::fabs(m11) < 1e-8f || std::fabs(det) < 1e-12f) {
        return inv;
    }

    const float invM00 = 1.0f / m00;
    const float invM11 = 1.0f / m11;
    const float i22 = m33 / det;
    const float i23 = -m23 / det;
    const float i32 = -m32 / det;
    const float i33 = m22 / det;

    inv.m[0] = invM00;
    inv.m[5] = invM11;
    inv.m[8] = -m20 * invM00 * i22;
    inv.m[9] = -m21 * invM11 * i22;
    inv.m[10] = i22;
    inv.m[11] = i23;
    inv.m[12] = -m20 * invM00 * i32;
    inv.m[13] = -m21 * invM11 * i32;
    inv.m[14] = i32;
    inv.m[15] = i33;
    return inv;
}

StereoFov ScaleStereoFov(const StereoFov& raw, float scale) {
    if (scale < 0.60f) scale = 0.60f;
    if (scale > 1.00f) scale = 1.00f;

    StereoFov out{};
    out.angleLeft  = std::atan(std::tan(raw.angleLeft)  * scale);
    out.angleRight = std::atan(std::tan(raw.angleRight) * scale);
    out.angleUp    = std::atan(std::tan(raw.angleUp)    * scale);
    out.angleDown  = std::atan(std::tan(raw.angleDown)  * scale);
    return out;
}

void ComputeStereoFovForDegrees(
    const StereoFov& rawEyeFov,
    float stereoFovDeg,
    float baseFovY,
    StereoFov& outGameFov,
    StereoFov& outXrFov) {
    float safeDeg = stereoFovDeg;
    if (safeDeg < 60.0f) safeDeg = 60.0f;
    if (safeDeg > 172.0f) safeDeg = 172.0f;

    constexpr float kDegToRad = 0.017453292519943295f;
    const float rawHFov = std::max(0.2f, rawEyeFov.angleRight - rawEyeFov.angleLeft);
    const float k = std::tan(0.5f * safeDeg * kDegToRad) / std::tan(0.5f * rawHFov);

    float gameScale = k;
    if (baseFovY > 0.15f && baseFovY < 1.15f) {
        const float zoomRatio = std::tan(0.5f * baseFovY) / std::tan(0.5f * 1.35f);
        gameScale *= zoomRatio;
    }

    auto scaleAngles = [](const StereoFov& r, float s) -> StereoFov {
        StereoFov o{};
        o.angleLeft  = std::atan(std::tan(r.angleLeft)  * s);
        o.angleRight = std::atan(std::tan(r.angleRight) * s);
        o.angleUp    = std::atan(std::tan(r.angleUp)    * s);
        o.angleDown  = std::atan(std::tan(r.angleDown)  * s);
        return o;
    };

    outGameFov = scaleAngles(rawEyeFov, gameScale);
    const float xrScale = std::min(1.0f, k);
    outXrFov = scaleAngles(rawEyeFov, xrScale);
}

float WrapAngleRad(float angle) {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    while (angle > kPi) angle -= kTwoPi;
    while (angle < -kPi) angle += kTwoPi;
    return angle;
}

void ExtractYawPitchFromBasis(const Mat4& worldTransform, float& outYaw, float& outPitch) {
    const float rx = worldTransform.m[0], rz = worldTransform.m[2];
    const float zx = worldTransform.m[8], zy = worldTransform.m[9], zz = worldTransform.m[10];
    (void)rx; (void)rz;
    outYaw = std::atan2(zx, zz);
    float sinPitch = -zy;
    if (sinPitch > 1.0f) sinPitch = 1.0f;
    if (sinPitch < -1.0f) sinPitch = -1.0f;
    outPitch = std::asin(sinPitch);
}

void ExtractYawPitchRollFromQuat(const Quat& q, float& outYaw, float& outPitch, float& outRoll) {
    Vec3 r{}, u{}, z{};
    QuatToBasisRowMajor(q, r, u, z);
    outYaw = std::atan2(z.x, z.z);
    float sinPitch = -z.y;
    if (sinPitch > 1.0f) sinPitch = 1.0f;
    if (sinPitch < -1.0f) sinPitch = -1.0f;
    outPitch = std::asin(sinPitch);
    outRoll = std::atan2(r.y, u.y);
}

Mat4 ComposeHeadAimEyeTransform(
    const Mat4& baseTransform,
    float errYaw,
    float errPitch,
    float hmdRoll,
    const Vec3& relHmdPos,
    int eyeIndex,
    float ipdMeters,
    bool enable6DoF) {
    // Rotate baseTransform around world-up (0, 1, 0) for errYaw so high-pitch cameras
    // do not acquire spurious roll, then apply local X (errPitch) * Z (hmdRoll).
    const float cyw = std::cos(errYaw);
    const float syw = std::sin(errYaw);
    auto rotateWorldY = [cyw, syw](const Vec3& v) -> Vec3 {
        return {
            v.x * cyw + v.z * syw,
            v.y,
            -v.x * syw + v.z * cyw,
        };
    };

    const Vec3 baseR{baseTransform.m[0], baseTransform.m[1], baseTransform.m[2]};
    const Vec3 baseU{baseTransform.m[4], baseTransform.m[5], baseTransform.m[6]};
    const Vec3 baseZ{baseTransform.m[8], baseTransform.m[9], baseTransform.m[10]};

    const Vec3 yawedR = rotateWorldY(baseR);
    const Vec3 yawedU = rotateWorldY(baseU);
    const Vec3 yawedZ = rotateWorldY(baseZ);

    Mat4 yawedBase = baseTransform;
    yawedBase.m[0] = yawedR.x; yawedBase.m[1] = yawedR.y; yawedBase.m[2] = yawedR.z;
    yawedBase.m[4] = yawedU.x; yawedBase.m[5] = yawedU.y; yawedBase.m[6] = yawedU.z;
    yawedBase.m[8] = yawedZ.x; yawedBase.m[9] = yawedZ.y; yawedBase.m[10] = yawedZ.z;

    const float cp = std::cos(0.5f * errPitch), sp = std::sin(0.5f * errPitch);
    const float cr = std::cos(0.5f * hmdRoll), sr = std::sin(0.5f * hmdRoll);
    const Quat qPitchRoll{
        sp * cr,
        -sp * sr,
        cp * sr,
        cp * cr,
    };

    return ComposeEyeTransform(yawedBase, qPitchRoll, relHmdPos, eyeIndex, ipdMeters, enable6DoF);
}

} // namespace bf1vr
