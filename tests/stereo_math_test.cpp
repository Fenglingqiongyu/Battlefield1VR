#include "stereo/stereo_math.h"
#include "stereo/arm_ik.h"

#include <cmath>
#include <cstdio>

using namespace bf1vr;

namespace {

bool Near(float a, float b, float eps = 1e-5f) {
    return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
    // 1. Identity quaternion -> identity basis
    {
        Vec3 r{}, u{}, z{};
        QuatToBasisRowMajor({0.0f, 0.0f, 0.0f, 1.0f}, r, u, z);
        if (!Near(r.x, 1.0f) || !Near(u.y, 1.0f) || !Near(z.z, 1.0f)) {
            std::printf("FAIL: identity quat basis\n");
            return 1;
        }
    }

    // 2. ComposeEyeTransform (3DoF + IPD + 6DoF) + RigidInverseRowMajor * Transform == I
    {
        Mat4 base{};
        base.m[0] = 0.912525f; base.m[1] = 0.0f;       base.m[2] = -0.409021f; base.m[3] = 0.0f;
        base.m[4] = 0.088436f; base.m[5] = 0.976346f;  base.m[6] = 0.197300f;  base.m[7] = 0.0f;
        base.m[8] = 0.399346f; base.m[9] = -0.216213f; base.m[10] = 0.890940f; base.m[11] = 0.0f;
        base.m[12] = 228.961f; base.m[13] = 65.675f;   base.m[14] = 135.533f;  base.m[15] = 0.0f;

        // 45 deg yaw around +Y
        const float half = 0.5f * 0.78539816339f;
        Quat q{0.0f, std::sin(half), 0.0f, std::cos(half)};
        Vec3 delta{0.1f, 0.2f, -0.3f};

        Mat4 eyeL = ComposeEyeTransform(base, q, delta, 0, 0.064f, false);
        Mat4 eyeR = ComposeEyeTransform(base, q, delta, 1, 0.064f, false);

        // Distance between Left and Right eye positions must equal IPD (0.064m)
        float dx = eyeR.m[12] - eyeL.m[12];
        float dy = eyeR.m[13] - eyeL.m[13];
        float dz = eyeR.m[14] - eyeL.m[14];
        float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!Near(dist, 0.064f, 1e-4f)) {
            std::printf("FAIL: IPD distance=%.6f\n", dist);
            return 2;
        }

        // RigidInverseRowMajor * (eyeL with row3.w=1) == I
        Mat4 eyeLPos1 = eyeL;
        eyeLPos1.m[15] = 1.0f;
        Mat4 viewL = RigidInverseRowMajor(eyeL);
        Mat4 prod = MultiplyMat4(viewL, eyeLPos1);
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                float target = (r == c) ? 1.0f : 0.0f;
                if (!Near(prod.m[r * 4 + c], target, 1e-4f)) {
                    std::printf("FAIL: View * World != I at (%d,%d) = %f\n", r, c, prod.m[r * 4 + c]);
                    return 3;
                }
            }
        }

        // 6DoF shifts position relative to 3DoF
        Mat4 eyeL6 = ComposeEyeTransform(base, q, delta, 0, 0.064f, true);
        float shift = std::sqrt(
            (eyeL6.m[12] - eyeL.m[12]) * (eyeL6.m[12] - eyeL.m[12]) +
            (eyeL6.m[13] - eyeL.m[13]) * (eyeL6.m[13] - eyeL.m[13]) +
            (eyeL6.m[14] - eyeL.m[14]) * (eyeL6.m[14] - eyeL.m[14]));
        float expectedShift = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        if (!Near(shift, expectedShift, 1e-4f)) {
            std::printf("FAIL: 6DoF shift=%.6f expected=%.6f\n", shift, expectedShift);
            return 4;
        }
    }

    // 3. Reverse-Z asymmetric projection matrix
    {
        StereoFov fov{-0.8f, 0.9f, 0.85f, -0.85f};
        Mat4 proj = BuildReverseZAsymmetricProj(fov, 1e-6f, -1.0f, 0.06f, 0.0f);
        if (!Near(proj.m[10], 1e-6f) || !Near(proj.m[11], -1.0f) ||
            !Near(proj.m[14], 0.06f) || !Near(proj.m[15], 0.0f)) {
            std::printf("FAIL: Reverse-Z coefficients not preserved\n");
            return 5;
        }
        if (proj.m[0] <= 0.0f || proj.m[5] <= 0.0f || Near(proj.m[8], 0.0f)) {
            std::printf("FAIL: Asymmetric projection elements invalid\n");
            return 6;
        }
        Mat4 projInv = InverseReverseZProj(proj);
        Mat4 prod = MultiplyMat4(proj, projInv);
        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 4; ++c) {
                float target = (r == c) ? 1.0f : 0.0f;
                if (!Near(prod.m[r * 4 + c], target, 1e-4f)) {
                    std::printf("FAIL: Proj * ProjInv != I at (%d,%d) = %f\n", r, c, prod.m[r * 4 + c]);
                    return 7;
                }
            }
        }
    }

    // 4. ScaleStereoFov(0.85) boundary rays map to NDC +/-1.0
    {
        StereoFov raw{-0.75f, 0.85f, 0.80f, -0.82f};
        StereoFov scaled = ScaleStereoFov(raw, 0.85f);
        Mat4 proj = BuildReverseZAsymmetricProj(scaled, 1e-6f, -1.0f, 0.06f, 0.0f);

        // View-space boundary ray at z = -1.0: x = tan(angleLeft/Right), y = tan(angleUp/Down)
        auto projectNdcX = [&](float angle) {
            float x = std::tan(angle);
            float z = -1.0f;
            float xc = x * proj.m[0] + z * proj.m[8];
            float wc = z * proj.m[11];
            return xc / wc;
        };
        auto projectNdcY = [&](float angle) {
            float y = std::tan(angle);
            float z = -1.0f;
            float yc = y * proj.m[5] + z * proj.m[9];
            float wc = z * proj.m[11];
            return yc / wc;
        };

        if (!Near(projectNdcX(scaled.angleLeft), -1.0f, 1e-4f) ||
            !Near(projectNdcX(scaled.angleRight), 1.0f, 1e-4f) ||
            !Near(projectNdcY(scaled.angleDown), -1.0f, 1e-4f) ||
            !Near(projectNdcY(scaled.angleUp), 1.0f, 1e-4f)) {
            std::printf("FAIL: ScaleStereoFov boundary rays did not map to NDC +/-1.0\n");
            return 8;
        }
    }

    // 5. ExtractYawPitchFromBasis, ExtractYawPitchRollFromQuat, WrapAngleRad, ComposeHeadAimEyeTransform
    {
        if (!Near(WrapAngleRad(4.0f), 4.0f - 6.28318530718f, 1e-4f)) {
            std::printf("FAIL: WrapAngleRad\n");
            return 9;
        }

        const float testYaw = 0.45f;
        const float testPitch = 0.20f;
        const float cy = std::cos(0.5f * testYaw), sy = std::sin(0.5f * testYaw);
        const float cp = std::cos(0.5f * testPitch), sp = std::sin(0.5f * testPitch);
        Quat q{cy * sp, sy * cp, -sy * sp, cy * cp};

        float y = 0.0f, p = 0.0f, r = 0.0f;
        ExtractYawPitchRollFromQuat(q, y, p, r);
        if (!Near(y, testYaw, 1e-4f) || !Near(p, testPitch, 1e-4f) || !Near(r, 0.0f, 1e-4f)) {
            std::printf("FAIL: ExtractYawPitchRollFromQuat got (%f,%f,%f)\n", y, p, r);
            return 10;
        }

        Mat4 ident{};
        ident.m[0] = 1.0f; ident.m[5] = 1.0f; ident.m[10] = 1.0f; ident.m[15] = 0.0f;
        Mat4 eye = ComposeHeadAimEyeTransform(ident, testYaw, testPitch, 0.0f, {0,0,0}, 0, 0.064f, false);
        float ey = 0.0f, ep = 0.0f;
        ExtractYawPitchFromBasis(eye, ey, ep);
        if (!Near(ey, testYaw, 1e-4f) || !Near(ep, testPitch, 1e-4f)) {
            std::printf("FAIL: ComposeHeadAimEyeTransform got (%f,%f) expected (%f,%f)\n", ey, ep, testYaw, testPitch);
            return 11;
        }
    }

    // 6. 2-frame latency damped Head-Aim convergence simulation
    {
        float gameYaw = 0.0f;
        const float targetYaw = 0.25f;
        float filtErr = 0.0f;
        float prevFiltErr = 0.0f;
        int delayPipe[2] = {0, 0};
        const float dt = 1.0f / 72.0f;
        const float alpha = dt / (0.08f + dt);
        const float pxToRad = 0.002f;

        for (int frame = 0; frame < 60; ++frame) {
            gameYaw += static_cast<float>(delayPipe[0]) * (-pxToRad);
            delayPipe[0] = delayPipe[1];

            float err = WrapAngleRad(targetYaw - gameYaw);
            if (frame == 0) {
                filtErr = err;
                prevFiltErr = err;
            } else {
                filtErr += alpha * (err - filtErr);
            }
            float dErr = (filtErr - prevFiltErr) / dt;
            prevFiltErr = filtErr;

            int dx = 0;
            if (std::fabs(filtErr) > 0.010f) {
                float u = -(filtErr + 0.03f * dErr) * 140.0f;
                if (u > 18.0f) u = 18.0f;
                if (u < -18.0f) u = -18.0f;
                dx = static_cast<int>(std::lround(u));
            }
            delayPipe[1] = dx;
        }

        if (std::fabs(WrapAngleRad(targetYaw - gameYaw)) > 0.025f) {
            std::printf("FAIL: 2-frame latency Head-Aim did not converge (err=%f)\n",
                        WrapAngleRad(targetYaw - gameYaw));
            return 12;
        }
    }

    // 7. ComputeStereoFovForDegrees (60..180 + ADS zoom preservation)
    {
        StereoFov raw{-0.8f, 0.8f, 0.8f, -0.8f};
        StereoFov g60{}, x60{}, g180{}, x180{}, gAds{}, xAds{};
        ComputeStereoFovForDegrees(raw, 60.0f, 1.35f, g60, x60);
        ComputeStereoFovForDegrees(raw, 180.0f, 1.35f, g180, x180);
        ComputeStereoFovForDegrees(raw, 104.0f, 0.50f, gAds, xAds);

        if ((g60.angleRight - g60.angleLeft) >= (g180.angleRight - g180.angleLeft)) {
            std::printf("FAIL: FOV 60 not narrower than FOV 180\n");
            return 13;
        }
        if ((x180.angleRight - x180.angleLeft) > (raw.angleRight - raw.angleLeft) + 1e-4f) {
            std::printf("FAIL: OpenXR FOV exceeded raw headset FOV\n");
            return 14;
        }
        if ((gAds.angleRight - gAds.angleLeft) >= (g60.angleRight - g60.angleLeft)) {
            std::printf("FAIL: ADS zoom did not narrow game FOV\n");
            return 15;
        }
    }

    // 8. Stage B v2: 2-Bone Arm IK (到达精度、q/-q 防前臂反拧、Wep_Root 360° 检视挂载)
    {
        ArmIkInput in{};
        in.shoulderPos = {0.20f, 1.40f, 0.0f};
        in.animElbowPos = {0.20f, 1.12f, -0.05f};
        in.animWristPos = {0.20f, 1.12f, -0.33f};
        in.targetWristPos = {0.10f, 1.32f, -0.35f};
        in.polePos = {0.35f, 1.00f, 0.25f};
        in.targetHandRot = QuatNormalize({0.1f, 0.2f, 0.3f, 0.9f});

        const ArmIkOutput resPos = SolveTwoBoneArm(in);
        if (!resPos.valid) {
            std::printf("FAIL: SolveTwoBoneArm returned invalid\n");
            return 16;
        }
        const float dx = resPos.solvedWristPos.x - in.targetWristPos.x;
        const float dy = resPos.solvedWristPos.y - in.targetWristPos.y;
        const float dz = resPos.solvedWristPos.z - in.targetWristPos.z;
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > 0.002f) {
            std::printf("FAIL: SolveTwoBoneArm wrist error > 2mm\n");
            return 17;
        }

        // 验证 q 与 -q 给出完全相同的前臂 Roll（防 180° 反拧）
        ArmIkInput inNeg = in;
        inNeg.targetHandRot = {-in.targetHandRot.x, -in.targetHandRot.y, -in.targetHandRot.z, -in.targetHandRot.w};
        const ArmIkOutput resNeg = SolveTwoBoneArm(inNeg);
        if (std::fabs(resPos.foreArmRollRad - resNeg.foreArmRollRad) > 1e-4f) {
            std::printf("FAIL: SolveTwoBoneArm forearm roll sign wrap mismatch (%f vs %f)\n",
                        resPos.foreArmRollRad, resNeg.foreArmRollRad);
            return 18;
        }

        // 验证 Wep_Root 保持相对右手刚体距离不变（360° 检视无漂移）
        Vec3 wepPos{};
        Quat wepRot{};
        ComputeWepRootFromRightHand(
            {0.10f, 1.32f, -0.35f}, QuatNormalize({0.0f, 0.7071f, 0.0f, 0.7071f}),
            {0.20f, 1.12f, -0.33f}, {0.0f, 0.0f, 0.0f, 1.0f},
            {0.20f, 1.15f, -0.45f}, {0.0f, 0.0f, 0.0f, 1.0f},
            wepPos, wepRot);
        const float wx = wepPos.x - 0.10f, wy = wepPos.y - 1.32f, wz = wepPos.z - (-0.35f);
        const float origDist = std::sqrt(0.03f * 0.03f + 0.12f * 0.12f);
        if (std::fabs(std::sqrt(wx * wx + wy * wy + wz * wz) - origDist) > 1e-3f) {
            std::printf("FAIL: ComputeWepRootFromRightHand distance drifted\n");
            return 19;
        }
    }

    std::printf("PASS: all stereo_math_test checks\n");
    return 0;
}
