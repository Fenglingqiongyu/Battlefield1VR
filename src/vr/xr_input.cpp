#include "vr/xr_input.h"
#include "core/logger.h"
#include "stereo/stereo_math.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace bf1vr {

namespace {

void SendMouseButtonWin32(bool down, bool rightButton) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    if (rightButton) {
        in.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    } else {
        in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    }
    SendInput(1, &in, sizeof(INPUT));
}

// 发送平滑鼠标滚轮事件（用于巨幕模式下浏览服务器列表与设置页滚动）
void SendMouseWheelWin32(int delta) {
    if (delta == 0) {
        return;
    }
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    in.mi.mouseData = static_cast<DWORD>(delta);
    SendInput(1, &in, sizeof(INPUT));
}

// 将屏幕绝对坐标转为 SendInput 绝对鼠标移动，确保按住拖拽滑块/滚动条时游戏持续收到拖拽事件
void SendMouseMoveAbsoluteWin32(LONG screenX, LONG screenY) {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1 || vh <= 1) {
        return;
    }
    const double nx = static_cast<double>(screenX - vx) * 65535.0 / static_cast<double>(vw - 1);
    const double ny = static_cast<double>(screenY - vy) * 65535.0 / static_cast<double>(vh - 1);
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dx = static_cast<LONG>(std::max(0.0, std::min(65535.0, nx)));
    in.mi.dy = static_cast<LONG>(std::max(0.0, std::min(65535.0, ny)));
    SendInput(1, &in, sizeof(INPUT));
}

bool RaycastTheaterQuad(
    const XrPosef& rayPose,
    const XrPosef& quadPose,
    float quadWidth,
    float quadHeight,
    float& outU,
    float& outV,
    bool clampToQuad = false) {
    if (quadWidth <= 1e-4f || quadHeight <= 1e-4f) {
        return false;
    }

    Vec3 rayR{}, rayU{}, rayZ{};
    QuatToBasisRowMajor(
        {rayPose.orientation.x, rayPose.orientation.y, rayPose.orientation.z, rayPose.orientation.w},
        rayR, rayU, rayZ);
    const Vec3 rayDir{-rayZ.x, -rayZ.y, -rayZ.z};
    const Vec3 rayPos{rayPose.position.x, rayPose.position.y, rayPose.position.z};

    Vec3 qR{}, qU{}, qNormal{};
    QuatToBasisRowMajor(
        {quadPose.orientation.x, quadPose.orientation.y, quadPose.orientation.z, quadPose.orientation.w},
        qR, qU, qNormal);
    const Vec3 qPos{quadPose.position.x, quadPose.position.y, quadPose.position.z};

    const float denom = rayDir.x * qNormal.x + rayDir.y * qNormal.y + rayDir.z * qNormal.z;
    if (std::fabs(denom) < 1e-4f) {
        return false;
    }

    const Vec3 diff{qPos.x - rayPos.x, qPos.y - rayPos.y, qPos.z - rayPos.z};
    const float t = (diff.x * qNormal.x + diff.y * qNormal.y + diff.z * qNormal.z) / denom;
    if (t <= 0.05f || t > 30.0f) {
        return false;
    }

    const Vec3 hit{
        rayPos.x + rayDir.x * t - qPos.x,
        rayPos.y + rayDir.y * t - qPos.y,
        rayPos.z + rayDir.z * t - qPos.z,
    };

    const float localX = hit.x * qR.x + hit.y * qR.y + hit.z * qR.z;
    const float localY = hit.x * qU.x + hit.y * qU.y + hit.z * qU.z;

    float u = 0.5f + (localX / quadWidth);
    float v = 0.5f - (localY / quadHeight);
    if (clampToQuad) {
        u = std::max(0.0f, std::min(1.0f, u));
        v = std::max(0.0f, std::min(1.0f, v));
    } else if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return false;
    }

    outU = u;
    outV = v;
    return true;
}

bool TrySuggestProfile(
    XrInstance instance,
    const char* profilePathStr,
    const std::vector<XrActionSuggestedBinding>& bindings) {
    XrPath profilePath = XR_NULL_PATH;
    if (XR_FAILED(xrStringToPath(instance, profilePathStr, &profilePath))) {
        return false;
    }
    XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    suggested.interactionProfile = profilePath;
    suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
    suggested.suggestedBindings = bindings.data();

    XrResult res = xrSuggestInteractionProfileBindings(instance, &suggested);
    if (XR_SUCCEEDED(res)) {
        return true;
    }
    if (res == XR_ERROR_PATH_UNSUPPORTED || res == XR_ERROR_FEATURE_UNSUPPORTED) {
        LOG_INFO("XrInput: profile %s unsupported (%d)", profilePathStr, static_cast<int>(res));
    } else {
        LOG_WARN("XrInput: suggest bindings for %s failed (%d)", profilePathStr, static_cast<int>(res));
    }
    return false;
}

XrPath ToPath(XrInstance instance, const char* s) {
    XrPath p = XR_NULL_PATH;
    xrStringToPath(instance, s, &p);
    return p;
}

} // namespace

bool XrInput::Init(XrInstance instance, XrSession session) {
    Shutdown();
    if (instance == XR_NULL_HANDLE || session == XR_NULL_HANDLE) {
        return false;
    }

    m_instance = instance;
    m_session = session;
    m_leftHandPath = ToPath(m_instance, "/user/hand/left");
    m_rightHandPath = ToPath(m_instance, "/user/hand/right");
    if (!m_leftHandPath || !m_rightHandPath) {
        Shutdown();
        return false;
    }

    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::snprintf(asci.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "bf1vr_input");
    std::snprintf(asci.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE, "BF1VR Input");
    asci.priority = 0;
    if (XR_FAILED(xrCreateActionSet(m_instance, &asci, &m_actionSet))) {
        Shutdown();
        return false;
    }

    auto createAction = [this](const char* name, const char* locName, XrActionType type, XrPath subPath, XrAction& out) {
        XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
        std::snprintf(aci.actionName, XR_MAX_ACTION_NAME_SIZE, "%s", name);
        std::snprintf(aci.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "%s", locName);
        aci.actionType = type;
        aci.countSubactionPaths = 1;
        aci.subactionPaths = &subPath;
        return XR_SUCCEEDED(xrCreateAction(m_actionSet, &aci, &out));
    };

    bool ok =
        createAction("left_aim_pose", "Left Aim Pose", XR_ACTION_TYPE_POSE_INPUT, m_leftHandPath, m_leftAimPoseAction) &&
        createAction("left_grip_pose", "Left Grip Pose", XR_ACTION_TYPE_POSE_INPUT, m_leftHandPath, m_leftGripPoseAction) &&
        createAction("left_stick", "Left Stick", XR_ACTION_TYPE_VECTOR2F_INPUT, m_leftHandPath, m_leftStickAction) &&
        createAction("left_stick_click", "Left Stick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftStickClickAction) &&
        createAction("left_trigger", "Left Trigger", XR_ACTION_TYPE_FLOAT_INPUT, m_leftHandPath, m_leftTriggerAction) &&
        createAction("left_grip", "Left Grip", XR_ACTION_TYPE_FLOAT_INPUT, m_leftHandPath, m_leftGripAction) &&
        createAction("left_x", "Left X", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftXAction) &&
        createAction("left_y", "Left Y", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftYAction) &&
        createAction("left_stick_touch", "Left Stick Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftStickTouchAction) &&
        createAction("left_trigger_touch", "Left Trigger Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftTriggerTouchAction) &&
        createAction("left_x_touch", "Left X Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftXTouchAction) &&
        createAction("left_y_touch", "Left Y Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_leftHandPath, m_leftYTouchAction) &&
        createAction("aim_pose", "Right Aim Pose", XR_ACTION_TYPE_POSE_INPUT, m_rightHandPath, m_aimPoseAction) &&
        createAction("right_grip_pose", "Right Grip Pose", XR_ACTION_TYPE_POSE_INPUT, m_rightHandPath, m_rightGripPoseAction) &&
        createAction("right_stick", "Right Stick", XR_ACTION_TYPE_VECTOR2F_INPUT, m_rightHandPath, m_rightStickAction) &&
        createAction("right_stick_click", "Right Stick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightStickClickAction) &&
        createAction("right_trigger", "Right Trigger", XR_ACTION_TYPE_FLOAT_INPUT, m_rightHandPath, m_rightTriggerAction) &&
        createAction("right_grip", "Right Grip", XR_ACTION_TYPE_FLOAT_INPUT, m_rightHandPath, m_rightGripAction) &&
        createAction("right_a", "Right A", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightAAction) &&
        createAction("right_b", "Right B", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightBAction) &&
        createAction("right_stick_touch", "Right Stick Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightStickTouchAction) &&
        createAction("right_trigger_touch", "Right Trigger Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightTriggerTouchAction) &&
        createAction("right_a_touch", "Right A Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightATouchAction) &&
        createAction("right_b_touch", "Right B Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, m_rightHandPath, m_rightBTouchAction);

    if (!ok) {
        Shutdown();
        return false;
    }

    std::vector<XrActionSuggestedBinding> fullBindingsNoTouch = {
        {m_leftAimPoseAction,     ToPath(m_instance, "/user/hand/left/input/aim/pose")},
        {m_leftGripPoseAction,    ToPath(m_instance, "/user/hand/left/input/grip/pose")},
        {m_leftStickAction,       ToPath(m_instance, "/user/hand/left/input/thumbstick")},
        {m_leftStickClickAction,  ToPath(m_instance, "/user/hand/left/input/thumbstick/click")},
        {m_leftTriggerAction,     ToPath(m_instance, "/user/hand/left/input/trigger/value")},
        {m_leftGripAction,        ToPath(m_instance, "/user/hand/left/input/squeeze/value")},
        {m_leftXAction,           ToPath(m_instance, "/user/hand/left/input/x/click")},
        {m_leftYAction,           ToPath(m_instance, "/user/hand/left/input/y/click")},
        {m_aimPoseAction,         ToPath(m_instance, "/user/hand/right/input/aim/pose")},
        {m_rightGripPoseAction,   ToPath(m_instance, "/user/hand/right/input/grip/pose")},
        {m_rightStickAction,      ToPath(m_instance, "/user/hand/right/input/thumbstick")},
        {m_rightStickClickAction, ToPath(m_instance, "/user/hand/right/input/thumbstick/click")},
        {m_rightTriggerAction,    ToPath(m_instance, "/user/hand/right/input/trigger/value")},
        {m_rightGripAction,       ToPath(m_instance, "/user/hand/right/input/squeeze/value")},
        {m_rightAAction,          ToPath(m_instance, "/user/hand/right/input/a/click")},
        {m_rightBAction,          ToPath(m_instance, "/user/hand/right/input/b/click")},
    };
    std::vector<XrActionSuggestedBinding> fullBindingsWithTouch = fullBindingsNoTouch;
    fullBindingsWithTouch.push_back({m_leftStickTouchAction,    ToPath(m_instance, "/user/hand/left/input/thumbstick/touch")});
    fullBindingsWithTouch.push_back({m_leftTriggerTouchAction,  ToPath(m_instance, "/user/hand/left/input/trigger/touch")});
    fullBindingsWithTouch.push_back({m_leftXTouchAction,        ToPath(m_instance, "/user/hand/left/input/x/touch")});
    fullBindingsWithTouch.push_back({m_leftYTouchAction,        ToPath(m_instance, "/user/hand/left/input/y/touch")});
    fullBindingsWithTouch.push_back({m_rightStickTouchAction,   ToPath(m_instance, "/user/hand/right/input/thumbstick/touch")});
    fullBindingsWithTouch.push_back({m_rightTriggerTouchAction, ToPath(m_instance, "/user/hand/right/input/trigger/touch")});
    fullBindingsWithTouch.push_back({m_rightATouchAction,       ToPath(m_instance, "/user/hand/right/input/a/touch")});
    fullBindingsWithTouch.push_back({m_rightBTouchAction,       ToPath(m_instance, "/user/hand/right/input/b/touch")});

    const char* profiles[] = {
        "/interaction_profiles/oculus/touch_controller",
        "/interaction_profiles/bytedance/pico4_controller",
    };
    for (const char* prof : profiles) {
        if (!TrySuggestProfile(m_instance, prof, fullBindingsWithTouch)) {
            LOG_WARN("XrInput: retrying %s without capacitive touch bindings", prof);
            TrySuggestProfile(m_instance, prof, fullBindingsNoTouch);
        }
    }

    std::vector<XrActionSuggestedBinding> simpleBindings = {
        {m_leftAimPoseAction,   ToPath(m_instance, "/user/hand/left/input/aim/pose")},
        {m_leftGripPoseAction,  ToPath(m_instance, "/user/hand/left/input/grip/pose")},
        {m_aimPoseAction,       ToPath(m_instance, "/user/hand/right/input/aim/pose")},
        {m_rightGripPoseAction, ToPath(m_instance, "/user/hand/right/input/grip/pose")},
        {m_rightTriggerAction,  ToPath(m_instance, "/user/hand/right/input/select/click")},
    };
    TrySuggestProfile(m_instance, "/interaction_profiles/khr/simple_controller", simpleBindings);

    auto createPoseSpace = [this](XrAction action, XrPath subPath, XrSpace& outSpace) -> bool {
        XrActionSpaceCreateInfo spci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        spci.action = action;
        spci.subactionPath = subPath;
        spci.poseInActionSpace.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
        spci.poseInActionSpace.position = {0.0f, 0.0f, 0.0f};
        return XR_SUCCEEDED(xrCreateActionSpace(m_session, &spci, &outSpace));
    };

    // 创建左右手 Aim + Grip 共 4 个 6DoF 动作空间
    if (!createPoseSpace(m_aimPoseAction, m_rightHandPath, m_aimSpace) ||
        !createPoseSpace(m_rightGripPoseAction, m_rightHandPath, m_rightGripSpace) ||
        !createPoseSpace(m_leftAimPoseAction, m_leftHandPath, m_leftAimSpace) ||
        !createPoseSpace(m_leftGripPoseAction, m_leftHandPath, m_leftGripSpace)) {
        Shutdown();
        return false;
    }

    XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attachInfo.countActionSets = 1;
    attachInfo.actionSets = &m_actionSet;
    if (XR_FAILED(xrAttachSessionActionSets(m_session, &attachInfo))) {
        Shutdown();
        return false;
    }

    m_initialized = true;
    LOG_INFO("XrInput: initialized dual-controller OpenXR action set");
    return true;
}

void XrInput::Shutdown() {
    if (m_prevSelectDown) {
        SendMouseButtonWin32(false, false);
        m_prevSelectDown = false;
    }
    if (m_prevBackDown) {
        SendMouseButtonWin32(false, true);
        m_prevBackDown = false;
    }
    if (m_aimSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_aimSpace);
        m_aimSpace = XR_NULL_HANDLE;
    }
    if (m_rightGripSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_rightGripSpace);
        m_rightGripSpace = XR_NULL_HANDLE;
    }
    if (m_leftAimSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_leftAimSpace);
        m_leftAimSpace = XR_NULL_HANDLE;
    }
    if (m_leftGripSpace != XR_NULL_HANDLE) {
        xrDestroySpace(m_leftGripSpace);
        m_leftGripSpace = XR_NULL_HANDLE;
    }
    if (m_actionSet != XR_NULL_HANDLE) {
        xrDestroyActionSet(m_actionSet);
        m_actionSet = XR_NULL_HANDLE;
    }
    m_leftAimPoseAction = XR_NULL_HANDLE;
    m_leftGripPoseAction = XR_NULL_HANDLE;
    m_leftStickAction = XR_NULL_HANDLE;
    m_leftStickClickAction = XR_NULL_HANDLE;
    m_leftTriggerAction = XR_NULL_HANDLE;
    m_leftGripAction = XR_NULL_HANDLE;
    m_leftXAction = XR_NULL_HANDLE;
    m_leftYAction = XR_NULL_HANDLE;
    m_leftStickTouchAction = XR_NULL_HANDLE;
    m_leftTriggerTouchAction = XR_NULL_HANDLE;
    m_leftXTouchAction = XR_NULL_HANDLE;
    m_leftYTouchAction = XR_NULL_HANDLE;
    m_aimPoseAction = XR_NULL_HANDLE;
    m_rightGripPoseAction = XR_NULL_HANDLE;
    m_rightStickAction = XR_NULL_HANDLE;
    m_rightStickClickAction = XR_NULL_HANDLE;
    m_rightTriggerAction = XR_NULL_HANDLE;
    m_rightGripAction = XR_NULL_HANDLE;
    m_rightAAction = XR_NULL_HANDLE;
    m_rightBAction = XR_NULL_HANDLE;
    m_rightStickTouchAction = XR_NULL_HANDLE;
    m_rightTriggerTouchAction = XR_NULL_HANDLE;
    m_rightATouchAction = XR_NULL_HANDLE;
    m_rightBTouchAction = XR_NULL_HANDLE;
    m_leftHandPath = XR_NULL_PATH;
    m_rightHandPath = XR_NULL_PATH;
    m_instance = XR_NULL_HANDLE;
    m_session = XR_NULL_HANDLE;
    m_initialized = false;
}

ControllerState XrInput::PollControllerState(
    XrSpace localSpace,
    XrTime displayTime,
    bool sessionRunning) {
    ControllerState out{};
    if (!m_initialized || !sessionRunning) {
        return out;
    }

    XrActiveActionSet activeSet{m_actionSet, XR_NULL_PATH};
    XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &activeSet;
    if (XR_FAILED(xrSyncActions(m_session, &syncInfo))) {
        return out;
    }

    auto readBool = [this, &out](XrAction act, XrPath hand) -> bool {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = hand;
        XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_SUCCEEDED(xrGetActionStateBoolean(m_session, &gi, &st)) && st.isActive) {
            out.controllersActive = true;
            return st.currentState == XR_TRUE;
        }
        return false;
    };

    auto readFloat = [this, &out](XrAction act, XrPath hand) -> float {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = hand;
        XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
        if (XR_SUCCEEDED(xrGetActionStateFloat(m_session, &gi, &st)) && st.isActive) {
            out.controllersActive = true;
            return st.currentState;
        }
        return 0.0f;
    };

    auto readVec2 = [this, &out](XrAction act, XrPath hand, float& x, float& y) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        gi.subactionPath = hand;
        XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (XR_SUCCEEDED(xrGetActionStateVector2f(m_session, &gi, &st)) && st.isActive) {
            out.controllersActive = true;
            x = st.currentState.x;
            y = st.currentState.y;
        }
    };

    readVec2(m_leftStickAction, m_leftHandPath, out.leftStickX, out.leftStickY);
    out.leftStickClick = readBool(m_leftStickClickAction, m_leftHandPath);
    out.leftTrigger = readFloat(m_leftTriggerAction, m_leftHandPath);
    out.leftGrip = readFloat(m_leftGripAction, m_leftHandPath);
    out.leftX = readBool(m_leftXAction, m_leftHandPath);
    out.leftY = readBool(m_leftYAction, m_leftHandPath);
    out.leftStickTouch = readBool(m_leftStickTouchAction, m_leftHandPath);
    out.leftTriggerTouch = readBool(m_leftTriggerTouchAction, m_leftHandPath);
    out.leftXTouch = readBool(m_leftXTouchAction, m_leftHandPath);
    out.leftYTouch = readBool(m_leftYTouchAction, m_leftHandPath);

    readVec2(m_rightStickAction, m_rightHandPath, out.rightStickX, out.rightStickY);
    out.rightStickClick = readBool(m_rightStickClickAction, m_rightHandPath);
    out.rightTrigger = readFloat(m_rightTriggerAction, m_rightHandPath);
    out.rightGrip = readFloat(m_rightGripAction, m_rightHandPath);
    out.rightA = readBool(m_rightAAction, m_rightHandPath);
    out.rightB = readBool(m_rightBAction, m_rightHandPath);
    out.rightStickTouch = readBool(m_rightStickTouchAction, m_rightHandPath);
    out.rightTriggerTouch = readBool(m_rightTriggerTouchAction, m_rightHandPath);
    out.rightATouch = readBool(m_rightATouchAction, m_rightHandPath);
    out.rightBTouch = readBool(m_rightBTouchAction, m_rightHandPath);

    if (localSpace != XR_NULL_HANDLE && displayTime != 0) {
        auto locatePose = [localSpace, displayTime, &out](XrSpace space, bool& valid, float pos[3], float ori[4]) {
            if (space == XR_NULL_HANDLE) {
                return;
            }
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            if (XR_SUCCEEDED(xrLocateSpace(space, localSpace, displayTime, &loc)) &&
                (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                valid = true;
                out.controllersActive = true;
                pos[0] = loc.pose.position.x;
                pos[1] = loc.pose.position.y;
                pos[2] = loc.pose.position.z;
                ori[0] = loc.pose.orientation.x;
                ori[1] = loc.pose.orientation.y;
                ori[2] = loc.pose.orientation.z;
                ori[3] = loc.pose.orientation.w;
            }
        };

        // 采样左右手 Aim 与 Grip 完整 6DoF 位姿（OpenXR LOCAL 空间）
        locatePose(m_aimSpace, out.aimPoseValid, out.aimPos, out.aimOri);
        locatePose(m_rightGripSpace, out.rightGripPoseValid, out.rightGripPos, out.rightGripOri);
        locatePose(m_leftAimSpace, out.leftAimPoseValid, out.leftAimPos, out.leftAimOri);
        locatePose(m_leftGripSpace, out.leftGripPoseValid, out.leftGripPos, out.leftGripOri);
    }

    return out;
}

bool XrInput::RaycastControllerQuad(
    const ControllerState& state,
    const XrPosef& quadPose,
    float quadWidth,
    float quadHeight,
    float& outU,
    float& outV) {
    if (!state.aimPoseValid) {
        return false;
    }
    XrPosef aimPose{};
    aimPose.position = {state.aimPos[0], state.aimPos[1], state.aimPos[2]};
    aimPose.orientation = {state.aimOri[0], state.aimOri[1], state.aimOri[2], state.aimOri[3]};
    return RaycastTheaterQuad(aimPose, quadPose, quadWidth, quadHeight, outU, outV);
}

void XrInput::ReleaseTheaterMouse() {
    if (m_prevSelectDown) {
        SendMouseButtonWin32(false, false);
        m_prevSelectDown = false;
    }
    if (m_prevBackDown) {
        SendMouseButtonWin32(false, true);
        m_prevBackDown = false;
    }
    m_wheelAccum = 0.0f;
}

TheaterCursorState XrInput::UpdateTheaterCursor(
    const ControllerState& state,
    const XrPosef& quadPose,
    float quadWidth,
    float quadHeight,
    HWND hwnd,
    bool enableControllerPointer,
    bool showDesktopCursor,
    float dtSec,
    float stickDeadzone) {
    TheaterCursorState out{};

    if (enableControllerPointer && state.aimPoseValid) {
        XrPosef aimPose{};
        aimPose.position = {state.aimPos[0], state.aimPos[1], state.aimPos[2]};
        aimPose.orientation = {state.aimOri[0], state.aimOri[1], state.aimOri[2], state.aimOri[3]};

        // 扳机迟滞（0.55 按下 / 0.45 松开），防止拖拽设置页滑块时因扳机微抖意外中断拖拽
        const bool selDown = m_prevSelectDown ? (state.rightTrigger > 0.45f) : (state.rightTrigger > 0.55f);
        const bool dragging = m_prevSelectDown && selDown;

        float u = 0.0f, v = 0.0f;
        if (RaycastTheaterQuad(aimPose, quadPose, quadWidth, quadHeight, u, v, dragging)) {
            out.visible = true;
            out.u = u;
            out.v = v;
            out.fromController = true;

            if (hwnd && IsWindow(hwnd)) {
                RECT rc{};
                if (GetClientRect(hwnd, &rc) && (rc.right > rc.left) && (rc.bottom > rc.top)) {
                    POINT pt{
                        static_cast<LONG>(u * static_cast<float>(rc.right - rc.left)),
                        static_cast<LONG>(v * static_cast<float>(rc.bottom - rc.top)),
                    };
                    if (ClientToScreen(hwnd, &pt)) {
                        SetCursorPos(pt.x, pt.y);
                        if (m_prevSelectDown) {
                            // 拖拽期间持续推送绝对 MOVE 事件，确保 BF1 滑块与滚动条顺滑跟手
                            SendMouseMoveAbsoluteWin32(pt.x, pt.y);
                        }
                    }
                }
            }

            if (selDown != m_prevSelectDown) {
                SendMouseButtonWin32(selDown, false);
                m_prevSelectDown = selDown;
            }
            bool backDown = state.rightB;
            if (backDown != m_prevBackDown) {
                SendMouseButtonWin32(backDown, true);
                m_prevBackDown = backDown;
            }

            // 射线指向主巨幕时，右手摇杆上下推映射为鼠标滚轮（带死区与平滑速率累加）
            const float dz = std::max(0.08f, std::min(0.75f, stickDeadzone));
            const float absY = std::fabs(state.rightStickY);
            if (absY > dz) {
                const float norm = (absY - dz) / std::max(0.05f, 1.0f - dz);
                const float sign = (state.rightStickY > 0.0f) ? 1.0f : -1.0f;
                const float dt = std::max(0.001f, std::min(0.1f, dtSec));
                // 严格按 WHEEL_DELTA(120) 整数倍发送滚轮事件（寒霜服务器浏览列表会截断 <120 的小增量）
                constexpr float kWheelStep = static_cast<float>(WHEEL_DELTA);
                m_wheelAccum += sign * norm * 8.0f * kWheelStep * dt;
                const int notches = static_cast<int>(m_wheelAccum / kWheelStep);
                if (notches != 0) {
                    SendMouseWheelWin32(notches * WHEEL_DELTA);
                    m_wheelAccum -= static_cast<float>(notches) * kWheelStep;
                }
            } else {
                m_wheelAccum = 0.0f;
            }
            return out;
        }
    }

    ReleaseTheaterMouse();

    if (showDesktopCursor && hwnd && IsWindow(hwnd)) {
        POINT pt{};
        RECT rc{};
        if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt) && GetClientRect(hwnd, &rc)) {
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;
            if (w > 0 && h > 0 && pt.x >= 0 && pt.x <= w && pt.y >= 0 && pt.y <= h) {
                out.visible = true;
                out.u = static_cast<float>(pt.x) / static_cast<float>(w);
                out.v = static_cast<float>(pt.y) / static_cast<float>(h);
                out.fromController = false;
            }
        }
    }

    return out;
}

} // namespace bf1vr
