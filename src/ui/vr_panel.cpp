#include "ui/vr_panel.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace bf1vr {

namespace {

constexpr int kPadX = 24;
constexpr int kStartY = 42;
constexpr int kRowH = 31;
constexpr int kRowGap = 2;

bool PointInRect(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

void FillSolidRect(HDC dc, const RECT& r, COLORREF color) {
    HBRUSH br = CreateSolidBrush(color);
    FillRect(dc, &r, br);
    DeleteObject(br);
}

void FrameSolidRect(HDC dc, const RECT& r, COLORREF color) {
    HBRUSH br = CreateSolidBrush(color);
    FrameRect(dc, &r, br);
    DeleteObject(br);
}

RECT MakeRowRect(int row) {
    int top = kStartY + row * (kRowH + kRowGap);
    return RECT{kPadX, top, VrSettingsPanel::kWidth - kPadX, top + kRowH - 4};
}

} // namespace

VrSettingsPanel::~VrSettingsPanel() {
    Shutdown();
}

bool VrSettingsPanel::Init() {
    if (m_pixels != nullptr) {
        return true;
    }

    BuildLayout();

    HDC screenDc = GetDC(nullptr);
    m_memDc = CreateCompatibleDC(screenDc);
    if (!m_memDc) {
        if (screenDc) ReleaseDC(nullptr, screenDc);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = kWidth;
    bmi.bmiHeader.biHeight = -kHeight;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    m_dib = CreateDIBSection(m_memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (screenDc) ReleaseDC(nullptr, screenDc);

    if (!m_dib || !bits) {
        Shutdown();
        return false;
    }

    m_pixels = static_cast<uint32_t*>(bits);
    m_oldBmp = static_cast<HBITMAP>(SelectObject(m_memDc, m_dib));

    m_titleFont = CreateFontW(
        20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    m_rowFont = CreateFontW(
        16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

    m_dirty = true;
    return true;
}

void VrSettingsPanel::Shutdown() {
    if (m_memDc && m_oldBmp) {
        SelectObject(m_memDc, m_oldBmp);
        m_oldBmp = nullptr;
    }
    if (m_titleFont) {
        DeleteObject(m_titleFont);
        m_titleFont = nullptr;
    }
    if (m_rowFont) {
        DeleteObject(m_rowFont);
        m_rowFont = nullptr;
    }
    if (m_dib) {
        DeleteObject(m_dib);
        m_dib = nullptr;
    }
    if (m_memDc) {
        DeleteDC(m_memDc);
        m_memDc = nullptr;
    }
    m_pixels = nullptr;
}

void VrSettingsPanel::SetOpen(bool open) {
    if (m_open != open) {
        m_open = open;
        m_dirty = true;
    }
}

bool VrSettingsPanel::ToggleOpen() {
    SetOpen(!m_open);
    return m_open;
}

void VrSettingsPanel::SetState(const PanelViewState& state) {
    if (std::memcmp(&m_state, &state, sizeof(PanelViewState)) != 0) {
        m_state = state;
        m_dirty = true;
    }
}

void VrSettingsPanel::SetHoverUV(bool visible, float u, float v) {
    PanelAction next = visible ? HitTestUV(u, v) : PanelAction::None;
    if (next != m_hoverAction) {
        m_hoverAction = next;
        m_dirty = true;
    }
}

void VrSettingsPanel::BuildLayout() {
    m_buttons.clear();
    m_sliders.clear();

    // Row 0 (Top Quick-Switch Bar): [ 巨幕模式 ] | [ 3D 立体 ] | [ 一键回正(F7) ]
    RECT r0 = MakeRowRect(0);
    int totalW = r0.right - r0.left;
    int gap = 10;
    int btnW = (totalW - 2 * gap) / 3;
    m_buttons.push_back({RECT{r0.left, r0.top, r0.left + btnW, r0.bottom}, PanelAction::SwitchToTheater});
    m_buttons.push_back({RECT{r0.left + btnW + gap, r0.top, r0.left + 2 * btnW + gap, r0.bottom}, PanelAction::SwitchToProjection});
    m_buttons.push_back({RECT{r0.left + 2 * (btnW + gap), r0.top, r0.right, r0.bottom}, PanelAction::Recenter});

    // Full-row toggle buttons: rows 1, 7, 8
    m_buttons.push_back({MakeRowRect(1), PanelAction::ToggleAutoSwitch});
    m_buttons.push_back({MakeRowRect(7), PanelAction::ToggleHeadAim});
    m_buttons.push_back({MakeRowRect(8), PanelAction::ToggleSnapTurn});

    // Row 10: split toggle row [ 追踪自由度 ] | [ 禁用 TAA ]
    RECT r10 = MakeRowRect(10);
    int mid10 = (r10.left + r10.right) / 2;
    m_buttons.push_back({RECT{r10.left, r10.top, mid10 - 6, r10.bottom}, PanelAction::Toggle6DoF});
    m_buttons.push_back({RECT{mid10 + 6, r10.top, r10.right, r10.bottom}, PanelAction::ToggleDisableTaa});

    // Row 11: split toggle row [ 桌面黑屏 ] | [ AFR 立体 ]
    RECT r11 = MakeRowRect(11);
    int mid11 = (r11.left + r11.right) / 2;
    m_buttons.push_back({RECT{r11.left, r11.top, mid11 - 6, r11.bottom}, PanelAction::ToggleDesktopCloak});
    m_buttons.push_back({RECT{mid11 + 6, r11.top, r11.right, r11.bottom}, PanelAction::ToggleAfrStereo});

    // Stepper + Slider rows: 2 (FOV), 3 (IPD + [设备]), 8 (Turn Speed)
    auto addSliderRow = [this](int row, PanelAction decAct, PanelAction sliderAct, PanelAction incAct, bool hasDeviceBtn) {
        RECT r = MakeRowRect(row);
        int rightEdge = r.right - 4;
        if (hasDeviceBtn) {
            RECT devBtn{rightEdge - 52, r.top + 3, rightEdge, r.bottom - 3};
            m_buttons.push_back({devBtn, PanelAction::ToggleDeviceIpd});
            rightEdge = devBtn.left - 6;
        }
        RECT plusBtn{rightEdge - 34, r.top + 3, rightEdge, r.bottom - 3};
        RECT minusBtn{plusBtn.left - 246, r.top + 3, plusBtn.left - 212, r.bottom - 3};
        RECT trackRect{minusBtn.right + 6, r.top + 4, plusBtn.left - 76, r.bottom - 4};
        m_buttons.push_back({minusBtn, decAct});
        m_buttons.push_back({plusBtn, incAct});
        m_sliders.push_back({trackRect, sliderAct});
    };

    // Simple Slider rows (no -/+ buttons): 4 (HUD Safe Area), 5 (Theater Dist)
    auto addSimpleSliderRow = [this](int row, PanelAction sliderAct) {
        RECT r = MakeRowRect(row);
        RECT valRect{r.right - 72, r.top, r.right - 8, r.bottom};
        RECT trackRect{r.left + 148, r.top + 4, valRect.left - 10, r.bottom - 4};
        m_sliders.push_back({trackRect, sliderAct});
    };

    addSliderRow(2, PanelAction::FovScaleDec, PanelAction::FovSlider, PanelAction::FovScaleInc, false);
    addSimpleSliderRow(3, PanelAction::ProjScaleSlider);
    addSliderRow(4, PanelAction::IpdDec, PanelAction::IpdSlider, PanelAction::IpdInc, true);
    addSimpleSliderRow(5, PanelAction::HudSafeAreaSlider);
    addSimpleSliderRow(6, PanelAction::TheaterDistSlider);
    addSliderRow(9, PanelAction::TurnSpeedDec, PanelAction::TurnSpeedSlider, PanelAction::TurnSpeedInc, false);

    // Row 12: [ 保存配置 ] | [ 关闭面板 ]
    RECT r12 = MakeRowRect(12);
    int mid = (r12.left + r12.right) / 2;
    m_buttons.push_back({RECT{r12.left, r12.top, mid - 8, r12.bottom}, PanelAction::SaveIni});
    m_buttons.push_back({RECT{mid + 8, r12.top, r12.right, r12.bottom}, PanelAction::ClosePanel});
}

PanelAction VrSettingsPanel::HitTestUV(float u, float v) const {
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return PanelAction::None;
    }
    int px = static_cast<int>(u * static_cast<float>(kWidth));
    int py = static_cast<int>(v * static_cast<float>(kHeight));
    for (const auto& b : m_buttons) {
        if (PointInRect(b.rect, px, py)) {
            return b.action;
        }
    }
    for (const auto& s : m_sliders) {
        if (PointInRect(s.rect, px, py)) {
            return s.action;
        }
    }
    return PanelAction::None;
}

bool VrSettingsPanel::HitTestSliderUV(float u, float v, PanelAction& outAction, float& outNorm01) const {
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return false;
    }
    int px = static_cast<int>(u * static_cast<float>(kWidth));
    int py = static_cast<int>(v * static_cast<float>(kHeight));
    for (const auto& s : m_sliders) {
        if (PointInRect(s.rect, px, py)) {
            outAction = s.action;
            int w = std::max(1, static_cast<int>(s.rect.right - s.rect.left));
            float t = static_cast<float>(px - s.rect.left) / static_cast<float>(w);
            outNorm01 = std::max(0.0f, std::min(1.0f, t));
            return true;
        }
    }
    return false;
}

bool VrSettingsPanel::RenderIfDirty() {
    if (!m_pixels) {
        if (!Init()) {
            return false;
        }
    }
    if (!m_dirty) {
        return false;
    }
    DrawPanel();
    m_dirty = false;
    return true;
}

void VrSettingsPanel::DrawPanel() {
    RECT full{0, 0, kWidth, kHeight};
    FillSolidRect(m_memDc, full, RGB(18, 22, 30));
    FrameSolidRect(m_memDc, full, RGB(70, 140, 220));

    SetBkMode(m_memDc, TRANSPARENT);
    HFONT oldFont = static_cast<HFONT>(SelectObject(m_memDc, m_titleFont));
    SetTextColor(m_memDc, RGB(230, 240, 255));
    RECT titleRect{kPadX, 6, kWidth - kPadX, 40};
    DrawTextW(m_memDc, L"BF1VR 控制面板", -1, &titleRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(m_memDc, m_rowFont);

    auto drawButtonBox = [this](const RECT& r, PanelAction act, const wchar_t* text, bool accent = false) {
        bool hover = (m_hoverAction == act && act != PanelAction::None);
        COLORREF bg = hover ? RGB(52, 96, 156) : (accent ? RGB(36, 72, 118) : RGB(32, 38, 50));
        COLORREF border = hover ? RGB(130, 200, 255) : RGB(64, 78, 98);
        FillSolidRect(m_memDc, r, bg);
        FrameSolidRect(m_memDc, r, border);
        SetTextColor(m_memDc, RGB(240, 245, 252));
        RECT tr{r.left + 12, r.top, r.right - 12, r.bottom};
        DrawTextW(m_memDc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    };

    auto drawCenteredBtn = [this](const RECT& r, PanelAction act, const wchar_t* text, COLORREF baseBg) {
        bool hover = (m_hoverAction == act);
        FillSolidRect(m_memDc, r, hover ? RGB(68, 122, 194) : baseBg);
        FrameSolidRect(m_memDc, r, hover ? RGB(140, 210, 255) : RGB(84, 104, 130));
        SetTextColor(m_memDc, RGB(245, 248, 255));
        RECT tr = r;
        DrawTextW(m_memDc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    // Row 0: Quick-Switch Bar
    RECT r0 = MakeRowRect(0);
    int totalW = r0.right - r0.left;
    int gap = 10;
    int btnW = (totalW - 2 * gap) / 3;
    drawCenteredBtn(
        RECT{r0.left, r0.top, r0.left + btnW, r0.bottom},
        PanelAction::SwitchToTheater,
        L"巨幕模式",
        !m_state.isProjection ? RGB(42, 94, 158) : RGB(36, 44, 58));
    drawCenteredBtn(
        RECT{r0.left + btnW + gap, r0.top, r0.left + 2 * btnW + gap, r0.bottom},
        PanelAction::SwitchToProjection,
        L"3D 立体",
        m_state.isProjection ? RGB(42, 94, 158) : RGB(36, 44, 58));
    drawCenteredBtn(
        RECT{r0.left + 2 * (btnW + gap), r0.top, r0.right, r0.bottom},
        PanelAction::Recenter,
        L"一键回正(F7)",
        RGB(44, 58, 76));

    wchar_t buf[128]{};

    // Row 1: Auto Switch Deploy/Menu
    swprintf_s(buf, L"自动切视角 (部署/菜单): %s", m_state.autoSwitchDeploy ? L"开启" : L"关闭");
    drawButtonBox(MakeRowRect(1), PanelAction::ToggleAutoSwitch, buf, m_state.autoSwitchDeploy);

    auto drawSliderRow = [&](
        int row,
        const wchar_t* label,
        const wchar_t* valStr,
        float norm01,
        PanelAction decAct,
        PanelAction sliderAct,
        PanelAction incAct,
        bool hasDeviceBtn) {
        RECT r = MakeRowRect(row);
        FillSolidRect(m_memDc, r, RGB(28, 34, 44));
        FrameSolidRect(m_memDc, r, RGB(58, 70, 88));
        SetTextColor(m_memDc, RGB(230, 238, 248));

        int rightEdge = r.right - 4;
        if (hasDeviceBtn) {
            RECT devBtn{rightEdge - 52, r.top + 3, rightEdge, r.bottom - 3};
            drawCenteredBtn(
                devBtn,
                PanelAction::ToggleDeviceIpd,
                L"设备",
                m_state.useDeviceIpd ? RGB(36, 108, 78) : RGB(44, 54, 70));
            rightEdge = devBtn.left - 6;
        }
        RECT plusBtn{rightEdge - 34, r.top + 3, rightEdge, r.bottom - 3};
        RECT valRect{plusBtn.left - 72, r.top, plusBtn.left - 2, r.bottom};
        RECT minusBtn{plusBtn.left - 246, r.top + 3, plusBtn.left - 212, r.bottom - 3};
        RECT trackRect{minusBtn.right + 6, r.top + 4, plusBtn.left - 76, r.bottom - 4};

        RECT lr{r.left + 12, r.top, minusBtn.left - 6, r.bottom};
        DrawTextW(m_memDc, label, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        drawCenteredBtn(minusBtn, decAct, L"-", RGB(44, 54, 70));
        drawCenteredBtn(plusBtn, incAct, L"+", RGB(44, 54, 70));

        // Slider track + fill bar + thumb
        bool hoverSlider = (m_hoverAction == sliderAct);
        FillSolidRect(m_memDc, trackRect, RGB(16, 20, 28));
        FrameSolidRect(m_memDc, trackRect, hoverSlider ? RGB(130, 200, 255) : RGB(70, 88, 112));
        float clamped = std::max(0.0f, std::min(1.0f, norm01));
        int fillW = static_cast<int>(clamped * static_cast<float>(trackRect.right - trackRect.left - 2));
        if (fillW > 0) {
            RECT fillR{trackRect.left + 1, trackRect.top + 4, trackRect.left + 1 + fillW, trackRect.bottom - 4};
            FillSolidRect(m_memDc, fillR, RGB(64, 152, 236));
        }
        int thumbX = trackRect.left + 2 + static_cast<int>(clamped * static_cast<float>(trackRect.right - trackRect.left - 8));
        RECT thumbR{thumbX - 3, trackRect.top + 1, thumbX + 4, trackRect.bottom - 1};
        FillSolidRect(m_memDc, thumbR, RGB(230, 242, 255));

        SetTextColor(m_memDc, RGB(230, 238, 248));
        DrawTextW(m_memDc, valStr, -1, &valRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    auto drawSimpleSliderRow = [&](
        int row,
        const wchar_t* label,
        const wchar_t* valStr,
        float norm01,
        PanelAction sliderAct) {
        RECT r = MakeRowRect(row);
        FillSolidRect(m_memDc, r, RGB(28, 34, 44));
        FrameSolidRect(m_memDc, r, RGB(58, 70, 88));
        SetTextColor(m_memDc, RGB(230, 238, 248));

        RECT valRect{r.right - 72, r.top, r.right - 8, r.bottom};
        RECT trackRect{r.left + 148, r.top + 4, valRect.left - 10, r.bottom - 4};
        RECT lr{r.left + 12, r.top, trackRect.left - 6, r.bottom};
        DrawTextW(m_memDc, label, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        bool hoverSlider = (m_hoverAction == sliderAct);
        FillSolidRect(m_memDc, trackRect, RGB(16, 20, 28));
        FrameSolidRect(m_memDc, trackRect, hoverSlider ? RGB(130, 200, 255) : RGB(70, 88, 112));
        float clamped = std::max(0.0f, std::min(1.0f, norm01));
        int fillW = static_cast<int>(clamped * static_cast<float>(trackRect.right - trackRect.left - 2));
        if (fillW > 0) {
            RECT fillR{trackRect.left + 1, trackRect.top + 4, trackRect.left + 1 + fillW, trackRect.bottom - 4};
            FillSolidRect(m_memDc, fillR, RGB(64, 152, 236));
        }
        int thumbX = trackRect.left + 2 + static_cast<int>(clamped * static_cast<float>(trackRect.right - trackRect.left - 8));
        RECT thumbR{thumbX - 3, trackRect.top + 1, thumbX + 4, trackRect.bottom - 1};
        FillSolidRect(m_memDc, thumbR, RGB(230, 242, 255));

        SetTextColor(m_memDc, RGB(230, 238, 248));
        DrawTextW(m_memDc, valStr, -1, &valRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    // Row 2: FOV 60-180 deg
    swprintf_s(buf, L"%.0f°", m_state.stereoFovDeg);
    drawSliderRow(
        2, L"立体视野 FOV", buf, (m_state.stereoFovDeg - 60.0f) / 120.0f,
        PanelAction::FovScaleDec, PanelAction::FovSlider, PanelAction::FovScaleInc, false);

    // Row 3: Projection Screen Scale 60% - 100%
    swprintf_s(buf, L"%.0f%%", m_state.projectionFovScale * 100.0f);
    drawSimpleSliderRow(
        3, L"屏幕视角", buf, (m_state.projectionFovScale - 0.60f) / 0.40f,
        PanelAction::ProjScaleSlider);

    // Row 4: IPD 20.0-120.0 mm + [设备]
    swprintf_s(buf, L"%.1fmm", m_state.ipdMeters * 1000.0f);
    drawSliderRow(
        4, L"瞳距 IPD", buf, (m_state.ipdMeters - 0.020f) / 0.100f,
        PanelAction::IpdDec, PanelAction::IpdSlider, PanelAction::IpdInc, true);

    // Row 5: HUD Safe Area 50% - 100%
    swprintf_s(buf, L"%.0f%%", m_state.hudSafeArea * 100.0f);
    drawSimpleSliderRow(
        5, L"HUD 安全区", buf, (m_state.hudSafeArea - 0.50f) / 0.50f,
        PanelAction::HudSafeAreaSlider);

    // Row 6: Theater Distance 0.8m - 3.5m
    swprintf_s(buf, L"%.2fm", m_state.theaterDistance);
    drawSimpleSliderRow(
        6, L"巨幕距离", buf, (m_state.theaterDistance - 0.80f) / 2.70f,
        PanelAction::TheaterDistSlider);

    swprintf_s(buf, L"瞄准模式: %s", m_state.enableHeadAim ? L"头瞄 (Stage A)" : L"6DoF 控枪 (自由视角)");
    drawButtonBox(MakeRowRect(7), PanelAction::ToggleHeadAim, buf, m_state.enableHeadAim);

    swprintf_s(buf, L"转向方式 (VRC): %s", m_state.snapTurn ? L"瞬移转向" : L"平滑转向");
    drawButtonBox(MakeRowRect(8), PanelAction::ToggleSnapTurn, buf);

    if (m_state.snapTurn) {
        swprintf_s(buf, L"%.0f°", m_state.snapTurnAngleDeg);
        drawSliderRow(
            9, L"转向速度", buf, (m_state.snapTurnAngleDeg - 10.0f) / 80.0f,
            PanelAction::TurnSpeedDec, PanelAction::TurnSpeedSlider, PanelAction::TurnSpeedInc, false);
    } else {
        swprintf_s(buf, L"%.0f°/s", m_state.smoothTurnDegPerSec);
        drawSliderRow(
            9, L"转向速度", buf, (m_state.smoothTurnDegPerSec - 15.0f) / 345.0f,
            PanelAction::TurnSpeedDec, PanelAction::TurnSpeedSlider, PanelAction::TurnSpeedInc, false);
    }

    RECT r10 = MakeRowRect(10);
    int mid10 = (r10.left + r10.right) / 2;
    swprintf_s(buf, L"自由度: %s", m_state.enable6DoF ? L"6DoF 载具" : L"3DoF 步兵");
    drawButtonBox(RECT{r10.left, r10.top, mid10 - 6, r10.bottom}, PanelAction::Toggle6DoF, buf, m_state.enable6DoF);
    swprintf_s(buf, L"Disable TAA: %s", m_state.disableTaa ? L"ON" : L"OFF");
    drawButtonBox(RECT{mid10 + 6, r10.top, r10.right, r10.bottom}, PanelAction::ToggleDisableTaa, buf, m_state.disableTaa);

    RECT r11 = MakeRowRect(11);
    int mid11 = (r11.left + r11.right) / 2;
    swprintf_s(buf, L"桌面黑屏(F11): %s", m_state.desktopCloaked ? L"黑屏" : L"显示");
    drawButtonBox(RECT{r11.left, r11.top, mid11 - 6, r11.bottom}, PanelAction::ToggleDesktopCloak, buf, m_state.desktopCloaked);
    swprintf_s(buf, L"AFR 立体: %s", m_state.afrStereo ? L"开启" : L"单眼同步");
    drawButtonBox(RECT{mid11 + 6, r11.top, r11.right, r11.bottom}, PanelAction::ToggleAfrStereo, buf, m_state.afrStereo);

    RECT r12 = MakeRowRect(12);
    int mid = (r12.left + r12.right) / 2;
    drawCenteredBtn(RECT{r12.left, r12.top, mid - 8, r12.bottom}, PanelAction::SaveIni, L"保存配置", RGB(32, 92, 64));
    drawCenteredBtn(RECT{mid + 8, r12.top, r12.right, r12.bottom}, PanelAction::ClosePanel, L"关闭面板", RGB(104, 42, 48));

    SelectObject(m_memDc, oldFont);

    const int total = kWidth * kHeight;
    for (int i = 0; i < total; ++i) {
        m_pixels[i] = (m_pixels[i] & 0x00FFFFFFu) | 0xEC000000u;
    }
}

} // namespace bf1vr
