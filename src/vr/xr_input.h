#pragma once

#include "input/infantry_controls.h"
#include <Windows.h>

#ifndef XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D11
#endif
#include <openxr/openxr.h>

namespace bf1vr {

struct TheaterCursorState {
    bool visible = false;
    float u = 0.5f; // [0..1] left->right on Theater quad
    float v = 0.5f; // [0..1] top->bottom on Theater quad
    bool fromController = false;
};

class XrInput {
public:
    bool Init(XrInstance instance, XrSession session);
    void Shutdown();

    /// Performs a single xrSyncActions per frame and returns both-hand controller state.
    ControllerState PollControllerState(
        XrSpace localSpace,
        XrTime displayTime,
        bool sessionRunning);

    /// Reuses `state` (no duplicate xrSyncActions) to intersect right-hand aim ray
    /// with the Theater quad, drive SetCursorPos/SendInput (含完整拖拽与右摇杆滚轮), and fall back to PC cursor.
    TheaterCursorState UpdateTheaterCursor(
        const ControllerState& state,
        const XrPosef& quadPose,
        float quadWidth,
        float quadHeight,
        HWND hwnd,
        bool enableControllerPointer,
        bool showDesktopCursor,
        float dtSec = 0.016f,
        float stickDeadzone = 0.25f);

    /// 离开主巨幕交互（如指向左侧快捷键列/虚拟键盘/设置面板或切入 3D 模式）时释放已按下的鼠标键
    void ReleaseTheaterMouse();

    static bool RaycastControllerQuad(
        const ControllerState& state,
        const XrPosef& quadPose,
        float quadWidth,
        float quadHeight,
        float& outU,
        float& outV);

private:
    XrInstance m_instance = XR_NULL_HANDLE;
    XrSession m_session = XR_NULL_HANDLE;
    XrActionSet m_actionSet = XR_NULL_HANDLE;

    XrPath m_leftHandPath = XR_NULL_PATH;
    XrPath m_rightHandPath = XR_NULL_PATH;

    // Left hand actions
    XrAction m_leftAimPoseAction = XR_NULL_HANDLE;
    XrAction m_leftGripPoseAction = XR_NULL_HANDLE;
    XrAction m_leftStickAction = XR_NULL_HANDLE;
    XrAction m_leftStickClickAction = XR_NULL_HANDLE;
    XrAction m_leftTriggerAction = XR_NULL_HANDLE;
    XrAction m_leftGripAction = XR_NULL_HANDLE;
    XrAction m_leftXAction = XR_NULL_HANDLE;
    XrAction m_leftYAction = XR_NULL_HANDLE;
    XrAction m_leftStickTouchAction = XR_NULL_HANDLE;
    XrAction m_leftTriggerTouchAction = XR_NULL_HANDLE;
    XrAction m_leftXTouchAction = XR_NULL_HANDLE;
    XrAction m_leftYTouchAction = XR_NULL_HANDLE;

    // Right hand actions
    XrAction m_aimPoseAction = XR_NULL_HANDLE;
    XrAction m_rightGripPoseAction = XR_NULL_HANDLE;
    XrAction m_rightStickAction = XR_NULL_HANDLE;
    XrAction m_rightStickClickAction = XR_NULL_HANDLE;
    XrAction m_rightTriggerAction = XR_NULL_HANDLE;
    XrAction m_rightGripAction = XR_NULL_HANDLE;
    XrAction m_rightAAction = XR_NULL_HANDLE;
    XrAction m_rightBAction = XR_NULL_HANDLE;
    XrAction m_rightStickTouchAction = XR_NULL_HANDLE;
    XrAction m_rightTriggerTouchAction = XR_NULL_HANDLE;
    XrAction m_rightATouchAction = XR_NULL_HANDLE;
    XrAction m_rightBTouchAction = XR_NULL_HANDLE;

    XrSpace m_aimSpace = XR_NULL_HANDLE;
    XrSpace m_rightGripSpace = XR_NULL_HANDLE;
    XrSpace m_leftAimSpace = XR_NULL_HANDLE;
    XrSpace m_leftGripSpace = XR_NULL_HANDLE;

    bool m_initialized = false;
    bool m_prevSelectDown = false;
    bool m_prevBackDown = false;
    float m_wheelAccum = 0.0f;
};

} // namespace bf1vr
