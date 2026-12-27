#include "ui/vr_panel.h"
#include "ui/theater_overlay.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace bf1vr;

static void DumpBgraFile(const std::string& path, const uint32_t* px, int w, int h) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return;
    std::fwrite(px, 4, static_cast<size_t>(w) * static_cast<size_t>(h), f);
    std::fclose(f);
}

int main(int argc, char** argv) {
    std::string dumpDir;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--dump-dir") == 0) {
            dumpDir = argv[i + 1];
        }
    }
    VrSettingsPanel panel;
    if (!panel.Init()) {
        std::printf("FAIL: VrSettingsPanel::Init failed\n");
        return 1;
    }

    PanelViewState st{};
    st.isProjection = true;
    st.stereoFovDeg = 104.0f;
    st.projectionFovScale = 0.80f;
    st.ipdMeters = 0.065f;
    st.disableTaa = false;
    st.hudSafeArea = 0.85f;
    st.theaterDistance = 2.5f;
    panel.SetState(st);

    if (!panel.RenderIfDirty()) {
        std::printf("FAIL: RenderIfDirty returned false on initial dirty state\n");
        return 2;
    }

    if (!dumpDir.empty()) {
        // 渲染一张处于 6DoF 自由控枪 + 3D 立体状态的真实设置面板截图供 README 展示
        PanelViewState demoSt = st;
        demoSt.enableHeadAim = false;
        demoSt.enable6DoF = true;
        demoSt.afrStereo = true;
        demoSt.disableTaa = true;
        demoSt.stereoFovDeg = 110.8f;
        demoSt.projectionFovScale = 0.91f;
        demoSt.ipdMeters = 0.069f;
        demoSt.hudSafeArea = 0.55f;
        panel.SetState(demoSt);
        panel.RenderIfDirty();
        DumpBgraFile(dumpDir + "\\vr_panel_640x480.bgra",
                     panel.GetPixelsBGRA(), VrSettingsPanel::kWidth, VrSettingsPanel::kHeight);
        panel.SetState(st);
        panel.RenderIfDirty();
    }

    const uint32_t* px = panel.GetPixelsBGRA();
    if (!px) {
        std::printf("FAIL: null pixel buffer\n");
        return 3;
    }

    bool anyNonZeroRgb = false;
    bool allAlphaSet = true;
    for (int i = 0; i < VrSettingsPanel::kWidth * VrSettingsPanel::kHeight; ++i) {
        if ((px[i] & 0x00FFFFFFu) != 0) anyNonZeroRgb = true;
        if ((px[i] >> 24) == 0) allAlphaSet = false;
    }
    if (!anyNonZeroRgb || !allAlphaSet) {
        std::printf("FAIL: pixel buffer invalid (rgb=%d alpha=%d)\n", anyNonZeroRgb ? 1 : 0, allAlphaSet ? 1 : 0);
        return 4;
    }

    // Verify top 3 quick-switch buttons + all other button rects hit-test via UV and fit within 640x480
    const auto& buttons = panel.GetButtons();
    if (buttons.size() < 18) {
        std::printf("FAIL: expected >=18 buttons, got %zu\n", buttons.size());
        return 5;
    }
    bool sawTheater = false, sawProj = false, sawRecenter = false, sawDisableTaa = false, sawAfrStereo = false;
    for (const auto& b : buttons) {
        if (b.rect.left < 0 || b.rect.top < 0 ||
            b.rect.right > VrSettingsPanel::kWidth || b.rect.bottom > VrSettingsPanel::kHeight) {
            std::printf("FAIL: button rect out of bounds action=%d\n", static_cast<int>(b.action));
            return 5;
        }
        if (b.action == PanelAction::SwitchToTheater) sawTheater = true;
        if (b.action == PanelAction::SwitchToProjection) sawProj = true;
        if (b.action == PanelAction::Recenter) sawRecenter = true;
        if (b.action == PanelAction::ToggleDisableTaa) sawDisableTaa = true;
        if (b.action == PanelAction::ToggleAfrStereo) sawAfrStereo = true;
        float cx = 0.5f * static_cast<float>(b.rect.left + b.rect.right) / static_cast<float>(VrSettingsPanel::kWidth);
        float cy = 0.5f * static_cast<float>(b.rect.top + b.rect.bottom) / static_cast<float>(VrSettingsPanel::kHeight);
        if (panel.HitTestUV(cx, cy) != b.action) {
            std::printf("FAIL: HitTestUV mismatch for action=%d\n", static_cast<int>(b.action));
            return 6;
        }
    }
    if (!sawTheater || !sawProj || !sawRecenter || !sawDisableTaa || !sawAfrStereo) {
        std::printf("FAIL: missing required buttons (theater=%d proj=%d recenter=%d taa=%d afr=%d)\n",
                    sawTheater ? 1 : 0, sawProj ? 1 : 0, sawRecenter ? 1 : 0, sawDisableTaa ? 1 : 0, sawAfrStereo ? 1 : 0);
        return 7;
    }

    // Verify all 6 sliders hit-test cleanly via HitTestSliderUV and fit within 640x480
    const auto& sliders = panel.GetSliders();
    if (sliders.size() != 6) {
        std::printf("FAIL: expected 6 sliders, got %zu\n", sliders.size());
        return 8;
    }
    bool sawProjScale = false, sawHudSafeArea = false, sawTheaterDist = false;
    for (const auto& s : sliders) {
        if (s.rect.left < 0 || s.rect.top < 0 ||
            s.rect.right > VrSettingsPanel::kWidth || s.rect.bottom > VrSettingsPanel::kHeight) {
            std::printf("FAIL: slider rect out of bounds action=%d\n", static_cast<int>(s.action));
            return 8;
        }
        if (s.action == PanelAction::ProjScaleSlider) sawProjScale = true;
        if (s.action == PanelAction::HudSafeAreaSlider) sawHudSafeArea = true;
        if (s.action == PanelAction::TheaterDistSlider) sawTheaterDist = true;
        float cx = 0.5f * static_cast<float>(s.rect.left + s.rect.right) / static_cast<float>(VrSettingsPanel::kWidth);
        float cy = 0.5f * static_cast<float>(s.rect.top + s.rect.bottom) / static_cast<float>(VrSettingsPanel::kHeight);
        PanelAction act = PanelAction::None;
        float norm = -1.0f;
        if (!panel.HitTestSliderUV(cx, cy, act, norm) || act != s.action || norm < 0.40f || norm > 0.60f) {
            std::printf("FAIL: HitTestSliderUV mismatch for action=%d norm=%f\n", static_cast<int>(s.action), norm);
            return 9;
        }
    }
    if (!sawProjScale || !sawHudSafeArea || !sawTheaterDist) {
        std::printf("FAIL: missing new sliders (proj=%d hud=%d theater=%d)\n",
                    sawProjScale ? 1 : 0, sawHudSafeArea ? 1 : 0, sawTheaterDist ? 1 : 0);
        return 10;
    }

    panel.Shutdown();

    // Stage A: 测试巨幕左侧独立圆形快捷键列（透明底板、switch 防卡键、滚动与可拖拽虚拟键盘）
    {
        std::vector<TheaterShortcutItem> shortcuts = {
            {0x01, TheaterShortcutKind::Button, L"ESC", L"\x83DC\x5355"},
            {0x0F, TheaterShortcutKind::Switch, L"TAB", L"\x8BA1\x5206\x677F"},
            {0x24, TheaterShortcutKind::Button, L"J", L"\x804A\x5929"},
            {0x32, TheaterShortcutKind::Button, L"M", L"\x5927\x5730\x56FE\x5207\x6362"},
            {0x23, TheaterShortcutKind::Button, L"H", L"\x9690\x85CF\x804A\x5929\x6846"},
            {0x26, TheaterShortcutKind::Button, L"L", L"\x5C0F\x961F\x5217\x8868"},
        };
        TheaterOverlayUI ui;
        if (!ui.Init(shortcuts)) {
            std::printf("FAIL: TheaterOverlayUI::Init failed\n");
            return 20;
        }
        if (!ui.RenderDockIfDirty() || !ui.GetDockPixelsBGRA()) {
            std::printf("FAIL: TheaterOverlayUI::RenderDockIfDirty failed\n");
            return 21;
        }
        // 验证左上角空白像素完全透明（无一整块矩形大底板）
        if ((ui.GetDockPixelsBGRA()[0] >> 24) != 0) {
            std::printf("FAIL: Dock corner pixel is not transparent\n");
            return 22;
        }
        // 验证超过 4 个按钮支持摇杆滚动
        if (ui.GetDockMaxScroll() <= 10.0f) {
            std::printf("FAIL: Dock expected scrollable height for 6 buttons\n");
            return 23;
        }
        ui.ScrollDockByStick(-1.0f, 0.25f, 0.25f);
        if (ui.GetDockScrollOffset() <= 1.0f) {
            std::printf("FAIL: Dock did not scroll down on stick down\n");
            return 24;
        }
        ui.ScrollDockByStick(1.0f, 0.25f, 1.0f);

        // 验证第 1 项 (ESC, button) 点按触发 KeyDown+KeyUp，第 2 项 (TAB, switch) 首次点按仅触发 KeyDown 并自动释放
        std::vector<std::pair<uint16_t, bool>> keys;
        auto rec = [&keys](uint16_t sc, bool down) { keys.push_back({sc, down}); };
        const float uCenter = 0.5f;
        const float vBtn0 = 62.0f / static_cast<float>(TheaterOverlayUI::kDockHeight);
        const float vBtn1 = 168.0f / static_cast<float>(TheaterOverlayUI::kDockHeight);
        const float vKbdBtn = 582.0f / static_cast<float>(TheaterOverlayUI::kDockHeight);

        // 验证第 1 项 (ESC, button) 点击立即按下，经过 85ms 后由 UpdateTimedTaps 自动抬起（兼容寒霜帧轮询）
        if (!ui.ClickDockUV(uCenter, vBtn0, rec) || keys.size() != 1 ||
            keys[0].first != 0x01 || !keys[0].second) {
            std::printf("FAIL: button shortcut did not send immediate KeyDown\n");
            return 25;
        }
        ui.UpdateTimedTaps(0.04f, rec);
        if (keys.size() != 1) {
            std::printf("FAIL: button shortcut released too early\n");
            return 25;
        }
        ui.UpdateTimedTaps(0.06f, rec);
        if (keys.size() != 2 || keys[1].first != 0x01 || keys[1].second) {
            std::printf("FAIL: button shortcut did not release after hold window\n");
            return 25;
        }
        keys.clear();
        if (!ui.ClickDockUV(uCenter, vBtn1, rec) || !ui.IsShortcutSwitchActive(1) ||
            keys.size() != 1 || keys[0].first != 0x0F || !keys[0].second) {
            std::printf("FAIL: switch shortcut did not latch KeyDown\n");
            return 26;
        }
        keys.clear();
        ui.ReleaseAllSwitches(rec);
        if (ui.HasActiveSwitch() || keys.size() != 1 || keys[0].first != 0x0F || keys[0].second) {
            std::printf("FAIL: ReleaseAllSwitches did not send KeyUp\n");
            return 27;
        }

        // 验证底部固定「键盘」按钮展开虚拟键盘、拖拽栏命中与键盘渲染
        if (!ui.ClickDockUV(uCenter, vKbdBtn, rec) || !ui.IsKeyboardOpen()) {
            std::printf("FAIL: Keyboard dock button did not open keyboard\n");
            return 28;
        }
        if (!ui.RenderKeyboardIfDirty() || !ui.GetKeyboardPixelsBGRA()) {
            std::printf("FAIL: RenderKeyboardIfDirty failed\n");
            return 29;
        }
        if (!dumpDir.empty()) {
            ui.SetDockHoverUV(true, 0.5f, 0.25f);
            ui.RenderDockIfDirty();
            ui.SetKeyboardHoverUV(true, 0.45f, 0.52f);
            ui.RenderKeyboardIfDirty();
            DumpBgraFile(dumpDir + "\\vr_dock_128x640.bgra",
                         ui.GetDockPixelsBGRA(), TheaterOverlayUI::kDockWidth, TheaterOverlayUI::kDockHeight);
            DumpBgraFile(dumpDir + "\\vr_kbd_512x208.bgra",
                         ui.GetKeyboardPixelsBGRA(), TheaterOverlayUI::kKbdWidth, TheaterOverlayUI::kKbdHeight);
        }
        int hitIdx = -1;
        if (ui.HitTestKeyboardUV(0.35f, 16.0f / static_cast<float>(TheaterOverlayUI::kKbdHeight), hitIdx) !=
            KeyboardHitKind::DragBar) {
            std::printf("FAIL: Keyboard drag bar hit-test failed\n");
            return 30;
        }
        ui.Shutdown();
    }

    std::printf("PASS: all vr_panel_test checks\n");
    return 0;
}
