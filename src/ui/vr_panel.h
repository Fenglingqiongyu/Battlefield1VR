#pragma once

#include <Windows.h>
#include <cstdint>
#include <vector>

namespace bf1vr {

enum class PanelAction : int {
    None = 0,
    SwitchToTheater,
    SwitchToProjection,
    Recenter,
    ToggleAutoSwitch,
    FovScaleDec,
    FovScaleInc,
    FovSlider,
    ProjScaleSlider,
    IpdDec,
    IpdInc,
    IpdSlider,
    ToggleDeviceIpd,
    ToggleHeadAim,
    ToggleSnapTurn,
    TurnSpeedDec,
    TurnSpeedInc,
    TurnSpeedSlider,
    Toggle6DoF,
    ToggleDisableTaa,
    ToggleDesktopCloak,
    ToggleAfrStereo,
    HudSafeAreaSlider,
    TheaterDistSlider,
    SaveIni,
    ClosePanel,
};

struct PanelButtonRect {
    RECT rect{};
    PanelAction action = PanelAction::None;
};

struct PanelSliderRect {
    RECT rect{};
    PanelAction action = PanelAction::None;
};

struct PanelViewState {
    bool isProjection = false;
    bool autoSwitchDeploy = true;
    float stereoFovDeg = 104.0f;
    float projectionFovScale = 0.88f;
    float ipdMeters = 0.064f;
    bool useDeviceIpd = true;
    bool enableHeadAim = true;
    bool snapTurn = true;
    float snapTurnAngleDeg = 30.0f;
    float smoothTurnDegPerSec = 120.0f;
    bool enable6DoF = false;
    bool disableTaa = true;
    bool desktopCloaked = false;
    bool afrStereo = true;
    float hudSafeArea = 0.85f;
    float theaterDistance = 1.35f;
};

class VrSettingsPanel {
public:
    static constexpr int kWidth = 640;
    static constexpr int kHeight = 480;

    VrSettingsPanel() = default;
    ~VrSettingsPanel();

    VrSettingsPanel(const VrSettingsPanel&) = delete;
    VrSettingsPanel& operator=(const VrSettingsPanel&) = delete;

    bool Init();
    void Shutdown();

    void SetOpen(bool open);
    bool IsOpen() const { return m_open; }
    bool ToggleOpen();

    void SetState(const PanelViewState& state);
    const PanelViewState& GetState() const { return m_state; }
    void SetHoverUV(bool visible, float u, float v);

    /// Redraws into the 640x480 BGRA32 DIB only when dirty; returns true if pixels updated.
    bool RenderIfDirty();
    const uint32_t* GetPixelsBGRA() const { return m_pixels; }

    PanelAction HitTestUV(float u, float v) const;
    bool HitTestSliderUV(float u, float v, PanelAction& outAction, float& outNorm01) const;

    const std::vector<PanelButtonRect>& GetButtons() const { return m_buttons; }
    const std::vector<PanelSliderRect>& GetSliders() const { return m_sliders; }

private:
    void BuildLayout();
    void DrawPanel();

    bool m_open = false;
    bool m_dirty = true;
    PanelViewState m_state{};
    PanelAction m_hoverAction = PanelAction::None;

    HDC m_memDc = nullptr;
    HBITMAP m_dib = nullptr;
    HBITMAP m_oldBmp = nullptr;
    HFONT m_titleFont = nullptr;
    HFONT m_rowFont = nullptr;
    uint32_t* m_pixels = nullptr;

    std::vector<PanelButtonRect> m_buttons;
    std::vector<PanelSliderRect> m_sliders;
};

} // namespace bf1vr
