#include "ui/theater_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bf1vr {

namespace {

constexpr int kCircleCx = TheaterOverlayUI::kDockWidth / 2; // 64
constexpr int kCircleRadius = 46;
constexpr int kScrollTop = 10;
constexpr int kScrollBottom = 516;   // 上方自定义快捷键滚动可视区底部
constexpr int kItemPitch = 106;      // 每个独立圆形按钮的垂直中心间距
constexpr int kKeyboardBtnCy = 582;  // 底部固定锚定的「键盘」圆形按钮中心 Y

constexpr uint16_t kScanLeftShift = 0x2A;

bool PointInRect(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

// 将预乘 Alpha 像素写入 BGRA32 缓冲（OpenXR 默认要求预乘 Alpha，彻底消除边缘黑晕）
inline uint32_t PackPremulBGRA(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const uint32_t pr = (static_cast<uint32_t>(r) * a + 127u) / 255u;
    const uint32_t pg = (static_cast<uint32_t>(g) * a + 127u) / 255u;
    const uint32_t pb = (static_cast<uint32_t>(b) * a + 127u) / 255u;
    return (static_cast<uint32_t>(a) << 24) | (pr << 16) | (pg << 8) | pb;
}

// 预乘 Alpha 混合（src over dst）
inline uint32_t BlendPremulOver(uint32_t dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0) {
        return dst;
    }
    const uint32_t invA = 255u - sa;
    const uint32_t da = (dst >> 24) & 0xFFu;
    const uint32_t dr = (dst >> 16) & 0xFFu;
    const uint32_t dg = (dst >> 8) & 0xFFu;
    const uint32_t db = dst & 0xFFu;

    const uint32_t psr = (static_cast<uint32_t>(sr) * sa + 127u) / 255u;
    const uint32_t psg = (static_cast<uint32_t>(sg) * sa + 127u) / 255u;
    const uint32_t psb = (static_cast<uint32_t>(sb) * sa + 127u) / 255u;

    const uint32_t outA = std::min<uint32_t>(255u, sa + (da * invA + 127u) / 255u);
    const uint32_t outR = std::min<uint32_t>(255u, psr + (dr * invA + 127u) / 255u);
    const uint32_t outG = std::min<uint32_t>(255u, psg + (dg * invA + 127u) / 255u);
    const uint32_t outB = std::min<uint32_t>(255u, psb + (db * invA + 127u) / 255u);
    return (outA << 24) | (outR << 16) | (outG << 8) | outB;
}

// 在 BGRA32 缓冲中绘制反走样磨砂圆形按钮（支持可视区垂直裁剪与悬浮/激活高亮描边）
void DrawFrostedCircle(
    uint32_t* pixels,
    int texW,
    int texH,
    int cx,
    int cy,
    int radius,
    int clipTop,
    int clipBottom,
    bool hovered,
    bool active) {
    const int minY = std::max(0, std::max(clipTop, cy - radius - 2));
    const int maxY = std::min(texH - 1, std::min(clipBottom - 1, cy + radius + 2));
    const int minX = std::max(0, cx - radius - 2);
    const int maxX = std::min(texW - 1, cx + radius + 2);

    const float rOuter = static_cast<float>(radius);
    const float rInner = rOuter - 2.2f;

    // 磨砂玻璃主色与高光描边色
    const uint8_t fillR = active ? 28 : (hovered ? 46 : 26);
    const uint8_t fillG = active ? 118 : (hovered ? 78 : 38);
    const uint8_t fillB = active ? 92 : (hovered ? 124 : 58);
    const uint8_t fillA = active ? 236 : (hovered ? 228 : 206);

    const uint8_t rimR = active ? 96 : (hovered ? 120 : 145);
    const uint8_t rimG = active ? 238 : (hovered ? 215 : 178);
    const uint8_t rimB = active ? 196 : (hovered ? 255 : 215);
    const uint8_t rimA = active ? 245 : (hovered ? 240 : 165);

    for (int y = minY; y <= maxY; ++y) {
        const float dy = (static_cast<float>(y) + 0.5f) - static_cast<float>(cy);
        // 磨砂顶部轻微高光渐变，营造独立悬浮玻璃质感
        const float glassGrad = std::max(0.0f, std::min(1.0f, 0.5f - dy / (2.0f * rOuter)));
        const uint8_t gradBoost = static_cast<uint8_t>(glassGrad * 26.0f);

        for (int x = minX; x <= maxX; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - static_cast<float>(cx);
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist >= rOuter + 1.0f) {
                continue;
            }
            const float outerCov = std::max(0.0f, std::min(1.0f, (rOuter + 0.5f) - dist));
            uint32_t& dst = pixels[y * texW + x];

            if (dist <= rInner) {
                const uint8_t r = static_cast<uint8_t>(std::min<int>(255, fillR + gradBoost));
                const uint8_t g = static_cast<uint8_t>(std::min<int>(255, fillG + gradBoost));
                const uint8_t b = static_cast<uint8_t>(std::min<int>(255, fillB + gradBoost));
                const uint8_t a = static_cast<uint8_t>(static_cast<float>(fillA) * outerCov);
                dst = BlendPremulOver(dst, r, g, b, a);
            } else {
                const uint8_t a = static_cast<uint8_t>(static_cast<float>(rimA) * outerCov);
                dst = BlendPremulOver(dst, rimR, rimG, rimB, a);
            }
        }
    }
}

// 绘制反走样圆角矩形（用于虚拟键盘悬浮底板与单个键帽）
void DrawRoundedRect(
    uint32_t* pixels,
    int texW,
    int texH,
    const RECT& rect,
    float cornerR,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t a,
    bool drawBorder,
    uint8_t br,
    uint8_t bg,
    uint8_t bb,
    uint8_t ba) {
    const int minX = std::max(0, static_cast<int>(rect.left));
    const int maxX = std::min(texW - 1, static_cast<int>(rect.right) - 1);
    const int minY = std::max(0, static_cast<int>(rect.top));
    const int maxY = std::min(texH - 1, static_cast<int>(rect.bottom) - 1);
    if (minX > maxX || minY > maxY) {
        return;
    }

    const float halfW = 0.5f * static_cast<float>(rect.right - rect.left);
    const float halfH = 0.5f * static_cast<float>(rect.bottom - rect.top);
    const float cx = 0.5f * static_cast<float>(rect.left + rect.right);
    const float cy = 0.5f * static_cast<float>(rect.top + rect.bottom);
    const float rad = std::min(cornerR, std::min(halfW, halfH));
    const float bx = std::max(0.0f, halfW - rad);
    const float by = std::max(0.0f, halfH - rad);

    for (int y = minY; y <= maxY; ++y) {
        const float py = std::fabs((static_cast<float>(y) + 0.5f) - cy) - by;
        const float qy = std::max(0.0f, py);
        for (int x = minX; x <= maxX; ++x) {
            const float px = std::fabs((static_cast<float>(x) + 0.5f) - cx) - bx;
            const float qx = std::max(0.0f, px);
            const float sdf = std::sqrt(qx * qx + qy * qy) + std::min(std::max(px, py), 0.0f) - rad;
            if (sdf >= 0.75f) {
                continue;
            }
            const float cov = std::max(0.0f, std::min(1.0f, 0.5f - sdf));
            uint32_t& dst = pixels[y * texW + x];
            if (drawBorder && sdf > -1.35f) {
                dst = BlendPremulOver(dst, br, bg, bb, static_cast<uint8_t>(static_cast<float>(ba) * cov));
            } else {
                dst = BlendPremulOver(dst, r, g, b, static_cast<uint8_t>(static_cast<float>(a) * cov));
            }
        }
    }
}

// 将 GDI 绘制的文字区域（GDI 会将文字像素高 8 位 Alpha 清零）修复为正确的预乘不透明 Alpha
void FixupGdiTextAlphaInRect(
    uint32_t* pixels,
    int texW,
    int texH,
    const RECT& rect,
    const std::vector<uint32_t>& savedBg) {
    const int minX = std::max(0, static_cast<int>(rect.left));
    const int maxX = std::min(texW - 1, static_cast<int>(rect.right) - 1);
    const int minY = std::max(0, static_cast<int>(rect.top));
    const int maxY = std::min(texH - 1, static_cast<int>(rect.bottom) - 1);
    if (minX > maxX || minY > maxY) {
        return;
    }
    const int rw = maxX - minX + 1;
    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            const uint32_t cur = pixels[y * texW + x];
            const uint32_t old = savedBg[static_cast<size_t>((y - minY) * rw + (x - minX))];
            if (cur != old) {
                // GDI 修改了该像素的 RGB 且把 Alpha 写成了 0；保留背景可见度并确保文字完全不透明
                const uint8_t oldA = static_cast<uint8_t>((old >> 24) & 0xFFu);
                if (oldA == 0) {
                    pixels[y * texW + x] = old; // 防止文字越出透明圆钮边界产生杂点
                } else {
                    const uint8_t cr = static_cast<uint8_t>((cur >> 16) & 0xFFu);
                    const uint8_t cg = static_cast<uint8_t>((cur >> 8) & 0xFFu);
                    const uint8_t cb = static_cast<uint8_t>(cur & 0xFFu);
                    const uint8_t outA = std::max<uint8_t>(oldA, 245u);
                    pixels[y * texW + x] = PackPremulBGRA(cr, cg, cb, outA);
                }
            }
        }
    }
}

// 在圆形按钮内自适应缩放字体并自动换行居中绘制文字，确保永不超出圆钮边界
void DrawAdaptiveTextInCircle(
    HDC dc,
    uint32_t* pixels,
    int texW,
    int texH,
    int cx,
    int cy,
    int radius,
    int clipTop,
    int clipBottom,
    const std::wstring& text,
    HFONT const (&fonts)[5],
    COLORREF textColor) {
    if (text.empty()) {
        return;
    }

    const int innerW = std::max(24, radius * 2 - 16);
    const int innerH = std::max(24, radius * 2 - 18);

    // 1. 优先尝试单行从大到小匹配最合适字号
    HFONT chosenFont = fonts[4];
    bool useWrap = true;
    for (int i = 0; i < 5; ++i) {
        if (!fonts[i]) continue;
        SelectObject(dc, fonts[i]);
        SIZE sz{};
        if (GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz)) {
            if (sz.cx <= innerW && sz.cy <= innerH) {
                chosenFont = fonts[i];
                useWrap = false;
                break;
            }
        }
    }

    // 2. 若单行最小字号仍超宽，自动启用居中换行并寻找最大不越界字号
    RECT calcRc{};
    if (useWrap) {
        for (int i = 1; i < 5; ++i) {
            if (!fonts[i]) continue;
            SelectObject(dc, fonts[i]);
            RECT probe{0, 0, innerW, innerH};
            int h = DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &probe,
                              DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_CALCRECT);
            if (h <= innerH && (probe.right - probe.left) <= innerW) {
                chosenFont = fonts[i];
                calcRc = probe;
                break;
            }
            chosenFont = fonts[i];
            calcRc = probe;
        }
    } else {
        SelectObject(dc, chosenFont);
        SIZE sz{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz);
        calcRc = RECT{0, 0, sz.cx, sz.cy};
    }

    const int textH = std::min(innerH, static_cast<int>(calcRc.bottom - calcRc.top));
    RECT drawRc{
        cx - innerW / 2,
        cy - textH / 2,
        cx + innerW / 2,
        cy + textH / 2 + 2
    };
    RECT clippedRc{
        std::max(0, static_cast<int>(drawRc.left)),
        std::max(clipTop, static_cast<int>(drawRc.top)),
        std::min(texW, static_cast<int>(drawRc.right)),
        std::min(clipBottom, static_cast<int>(drawRc.bottom))
    };
    if (clippedRc.left >= clippedRc.right || clippedRc.top >= clippedRc.bottom) {
        return;
    }

    // 备份文字区域像素以便修复 GDI 清零的 Alpha 通道
    const int rw = clippedRc.right - clippedRc.left;
    const int rh = clippedRc.bottom - clippedRc.top;
    std::vector<uint32_t> savedBg(static_cast<size_t>(rw * rh));
    for (int y = clippedRc.top; y < clippedRc.bottom; ++y) {
        std::memcpy(
            &savedBg[static_cast<size_t>((y - clippedRc.top) * rw)],
            &pixels[y * texW + clippedRc.left],
            static_cast<size_t>(rw) * sizeof(uint32_t));
    }

    int savedDc = SaveDC(dc);
    IntersectClipRect(dc, clippedRc.left, clippedRc.top, clippedRc.right, clippedRc.bottom);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, textColor);
    SelectObject(dc, chosenFont);
    UINT flags = useWrap
        ? (DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX)
        : (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &drawRc, flags);
    RestoreDC(dc, savedDc);

    FixupGdiTextAlphaInRect(pixels, texW, texH, clippedRc, savedBg);
}

void DrawCenteredGdiTextInRect(
    HDC dc,
    uint32_t* pixels,
    int texW,
    int texH,
    const RECT& rect,
    const wchar_t* text,
    HFONT font,
    COLORREF color) {
    if (!text || !text[0]) {
        return;
    }
    RECT clipped{
        std::max(0, static_cast<int>(rect.left)),
        std::max(0, static_cast<int>(rect.top)),
        std::min(texW, static_cast<int>(rect.right)),
        std::min(texH, static_cast<int>(rect.bottom))
    };
    if (clipped.left >= clipped.right || clipped.top >= clipped.bottom) {
        return;
    }
    const int rw = clipped.right - clipped.left;
    const int rh = clipped.bottom - clipped.top;
    std::vector<uint32_t> savedBg(static_cast<size_t>(rw * rh));
    for (int y = clipped.top; y < clipped.bottom; ++y) {
        std::memcpy(
            &savedBg[static_cast<size_t>((y - clipped.top) * rw)],
            &pixels[y * texW + clipped.left],
            static_cast<size_t>(rw) * sizeof(uint32_t));
    }

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    SelectObject(dc, font);
    RECT drawRc = rect;
    DrawTextW(dc, text, -1, &drawRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    FixupGdiTextAlphaInRect(pixels, texW, texH, clipped, savedBg);
}

} // namespace

void SendHardwareKeyScan(uint16_t scanCode, bool down) {
    if (scanCode == 0) {
        return;
    }
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wScan = static_cast<WORD>(scanCode & 0xFFu);
    in.ki.dwFlags = KEYEVENTF_SCANCODE | (down ? 0u : KEYEVENTF_KEYUP);
    if ((scanCode & 0xE000u) == 0xE000u) {
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    SendInput(1, &in, sizeof(INPUT));
}

void SendHardwareKeyTap(uint16_t scanCode, bool withShift) {
    if (scanCode == 0) {
        return;
    }
    if (withShift) {
        SendHardwareKeyScan(kScanLeftShift, true);
    }
    SendHardwareKeyScan(scanCode, true);
    SendHardwareKeyScan(scanCode, false);
    if (withShift) {
        SendHardwareKeyScan(kScanLeftShift, false);
    }
}

TheaterOverlayUI::~TheaterOverlayUI() {
    Shutdown();
}

bool TheaterOverlayUI::Init(const std::vector<TheaterShortcutItem>& shortcuts) {
    SetShortcuts(shortcuts, nullptr);
    if (m_dockPixels && m_kbdPixels) {
        return true;
    }

    BuildKeyboardLayout();

    HDC screenDc = GetDC(nullptr);
    auto createDib = [screenDc](int w, int h, HDC& dc, HBITMAP& dib, HBITMAP& oldBmp, uint32_t*& pixels) -> bool {
        dc = CreateCompatibleDC(screenDc);
        if (!dc) return false;
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) return false;
        pixels = static_cast<uint32_t*>(bits);
        oldBmp = static_cast<HBITMAP>(SelectObject(dc, dib));
        return true;
    };

    const bool okDock = createDib(kDockWidth, kDockHeight, m_dockDc, m_dockDib, m_dockOldBmp, m_dockPixels);
    const bool okKbd = createDib(kKbdWidth, kKbdHeight, m_kbdDc, m_kbdDib, m_kbdOldBmp, m_kbdPixels);
    if (screenDc) {
        ReleaseDC(nullptr, screenDc);
    }
    if (!okDock || !okKbd) {
        Shutdown();
        return false;
    }

    // 预建 5 档自适应字体，优先使用微软雅黑 UI 以保证中文显示清晰居中
    static constexpr int kFontSizes[5] = {20, 17, 15, 13, 11};
    for (int i = 0; i < 5; ++i) {
        m_fonts[i] = CreateFontW(
            kFontSizes[i], 0, 0, 0, (i <= 1) ? FW_BOLD : FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    }
    m_kbdKeyFont = CreateFontW(
        16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    m_kbdSmallFont = CreateFontW(
        13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

    m_dockDirty = true;
    m_kbdDirty = true;
    return true;
}

void TheaterOverlayUI::Shutdown() {
    ReleaseAllSwitches(nullptr);

    if (m_dockDc && m_dockOldBmp) {
        SelectObject(m_dockDc, m_dockOldBmp);
        m_dockOldBmp = nullptr;
    }
    if (m_dockDib) {
        DeleteObject(m_dockDib);
        m_dockDib = nullptr;
    }
    if (m_dockDc) {
        DeleteDC(m_dockDc);
        m_dockDc = nullptr;
    }
    m_dockPixels = nullptr;

    if (m_kbdDc && m_kbdOldBmp) {
        SelectObject(m_kbdDc, m_kbdOldBmp);
        m_kbdOldBmp = nullptr;
    }
    if (m_kbdDib) {
        DeleteObject(m_kbdDib);
        m_kbdDib = nullptr;
    }
    if (m_kbdDc) {
        DeleteDC(m_kbdDc);
        m_kbdDc = nullptr;
    }
    m_kbdPixels = nullptr;

    for (auto& f : m_fonts) {
        if (f) {
            DeleteObject(f);
            f = nullptr;
        }
    }
    if (m_kbdKeyFont) {
        DeleteObject(m_kbdKeyFont);
        m_kbdKeyFont = nullptr;
    }
    if (m_kbdSmallFont) {
        DeleteObject(m_kbdSmallFont);
        m_kbdSmallFont = nullptr;
    }
}

void TheaterOverlayUI::SetShortcuts(const std::vector<TheaterShortcutItem>& shortcuts, const KeySendFn& sendFn) {
    ReleaseAllSwitches(sendFn);
    m_shortcuts.clear();
    m_shortcuts.reserve(shortcuts.size());
    for (const auto& item : shortcuts) {
        if (item.scanCode != 0) {
            m_shortcuts.push_back({item, false});
        }
    }
    m_dockScrollPx = 0.0f;
    m_dockHoverIdx = -1;
    m_dockDirty = true;
}

float TheaterOverlayUI::GetDockMaxScroll() const {
    const int contentH = static_cast<int>(m_shortcuts.size()) * kItemPitch + 12;
    const int viewH = kScrollBottom - kScrollTop;
    return (contentH > viewH) ? static_cast<float>(contentH - viewH) : 0.0f;
}

void TheaterOverlayUI::ScrollDockByStick(float stickY, float deadzone, float dtSec) {
    const float maxScroll = GetDockMaxScroll();
    if (maxScroll <= 0.5f) {
        return;
    }
    const float absY = std::fabs(stickY);
    if (absY <= deadzone) {
        return;
    }
    const float norm = (absY - deadzone) / std::max(0.05f, 1.0f - deadzone);
    // 上推摇杆向上回滚（减小偏移），下推摇杆向下浏览更多按钮（增大偏移）
    const float dir = (stickY > 0.0f) ? -1.0f : 1.0f;
    const float delta = dir * norm * 360.0f * std::max(0.001f, std::min(0.1f, dtSec));
    const float next = std::max(0.0f, std::min(maxScroll, m_dockScrollPx + delta));
    if (std::fabs(next - m_dockScrollPx) > 0.25f) {
        m_dockScrollPx = next;
        m_dockDirty = true;
    }
}

int TheaterOverlayUI::HitTestDockUV(float u, float v) const {
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return -1;
    }
    const float px = u * static_cast<float>(kDockWidth);
    const float py = v * static_cast<float>(kDockHeight);
    const float rSq = static_cast<float>(kCircleRadius * kCircleRadius);

    // 1. 优先命中底部固定锚定的「键盘」圆形按钮
    {
        const float dx = px - static_cast<float>(kCircleCx);
        const float dy = py - static_cast<float>(kKeyboardBtnCy);
        if (dx * dx + dy * dy <= rSq) {
            return -2;
        }
    }

    // 2. 命中上方滚动区内的独立圆形快捷键按钮
    if (py < static_cast<float>(kScrollTop) || py > static_cast<float>(kScrollBottom)) {
        return -1;
    }
    for (size_t i = 0; i < m_shortcuts.size(); ++i) {
        const float cy = static_cast<float>(kScrollTop + kCircleRadius + 6)
            + static_cast<float>(i) * static_cast<float>(kItemPitch)
            - m_dockScrollPx;
        const float dx = px - static_cast<float>(kCircleCx);
        const float dy = py - cy;
        if (dx * dx + dy * dy <= rSq) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void TheaterOverlayUI::SetDockHoverUV(bool visible, float u, float v) {
    const int next = visible ? HitTestDockUV(u, v) : -1;
    if (next != m_dockHoverIdx) {
        m_dockHoverIdx = next;
        m_dockDirty = true;
    }
}

bool TheaterOverlayUI::ClickDockUV(float u, float v, const KeySendFn& sendFn) {
    const int hit = HitTestDockUV(u, v);
    if (hit == -1) {
        return false;
    }
    if (hit == -2) {
        ToggleKeyboard();
        return true;
    }

    auto& entry = m_shortcuts[static_cast<size_t>(hit)];
    auto emitKey = [&sendFn](uint16_t sc, bool down) {
        if (sendFn) {
            sendFn(sc, down);
        } else {
            SendHardwareKeyScan(sc, down);
        }
    };

    if (entry.item.kind == TheaterShortcutKind::Switch) {
        entry.active = !entry.active;
        emitKey(entry.item.scanCode, entry.active);
        m_dockDirty = true;
    } else {
        // 普通点按型：先按住并保持 85ms 后自动抬起，确保寒霜引擎逐帧输入轮询稳定识别（如 ESC/J）
        EnqueueTimedTap(entry.item.scanCode, false, sendFn);
    }
    return true;
}

void TheaterOverlayUI::EnqueueTimedTap(uint16_t scanCode, bool withShift, const KeySendFn& sendFn) {
    if (scanCode == 0) {
        return;
    }
    auto emitKey = [&sendFn](uint16_t sc, bool down) {
        if (sendFn) {
            sendFn(sc, down);
        } else {
            SendHardwareKeyScan(sc, down);
        }
    };

    // 若同按键仍在按住队列中，先立即抬起旧记录再重新按下，避免重复按住状态错乱
    for (auto it = m_pendingTaps.begin(); it != m_pendingTaps.end();) {
        if (it->scanCode == scanCode) {
            emitKey(it->scanCode, false);
            if (it->withShift) {
                emitKey(kScanLeftShift, false);
            }
            it = m_pendingTaps.erase(it);
        } else {
            ++it;
        }
    }

    if (withShift) {
        emitKey(kScanLeftShift, true);
    }
    emitKey(scanCode, true);
    m_pendingTaps.push_back({scanCode, withShift, 0.085f});
}

void TheaterOverlayUI::UpdateTimedTaps(float dtSec, const KeySendFn& sendFn) {
    if (m_pendingTaps.empty()) {
        return;
    }
    const float clampedDt = std::max(0.0f, std::min(0.25f, dtSec));
    auto emitKey = [&sendFn](uint16_t sc, bool down) {
        if (sendFn) {
            sendFn(sc, down);
        } else {
            SendHardwareKeyScan(sc, down);
        }
    };

    for (auto it = m_pendingTaps.begin(); it != m_pendingTaps.end();) {
        it->remainingSec -= clampedDt;
        if (it->remainingSec <= 0.0f) {
            emitKey(it->scanCode, false);
            if (it->withShift) {
                emitKey(kScanLeftShift, false);
            }
            it = m_pendingTaps.erase(it);
        } else {
            ++it;
        }
    }
}

void TheaterOverlayUI::ReleaseAllSwitches(const KeySendFn& sendFn) {
    auto emitKey = [&sendFn](uint16_t sc, bool down) {
        if (sendFn) {
            sendFn(sc, down);
        } else {
            SendHardwareKeyScan(sc, down);
        }
    };

    // 同步释放所有尚未到期的定时点按，防止切换模式或失焦时卡键
    for (const auto& tap : m_pendingTaps) {
        emitKey(tap.scanCode, false);
        if (tap.withShift) {
            emitKey(kScanLeftShift, false);
        }
    }
    m_pendingTaps.clear();

    bool changed = false;
    for (auto& entry : m_shortcuts) {
        if (entry.item.kind == TheaterShortcutKind::Switch && entry.active) {
            entry.active = false;
            emitKey(entry.item.scanCode, false);
            changed = true;
        }
    }
    if (changed) {
        m_dockDirty = true;
    }
}

bool TheaterOverlayUI::HasActiveSwitch() const {
    for (const auto& entry : m_shortcuts) {
        if (entry.item.kind == TheaterShortcutKind::Switch && entry.active) {
            return true;
        }
    }
    return false;
}

bool TheaterOverlayUI::IsShortcutSwitchActive(size_t index) const {
    if (index >= m_shortcuts.size()) {
        return false;
    }
    return m_shortcuts[index].active;
}

void TheaterOverlayUI::SetKeyboardOpen(bool open) {
    if (m_kbdOpen != open) {
        m_kbdOpen = open;
        if (!open) {
            m_kbdDragging = false;
            m_kbdHoverKind = KeyboardHitKind::None;
            m_kbdHoverKey = -1;
        }
        m_dockDirty = true;
        m_kbdDirty = true;
    }
}

bool TheaterOverlayUI::ToggleKeyboard() {
    SetKeyboardOpen(!m_kbdOpen);
    return m_kbdOpen;
}

void TheaterOverlayUI::SetKeyboardDragging(bool dragging) {
    if (m_kbdDragging != dragging) {
        m_kbdDragging = dragging;
        m_kbdDirty = true;
    }
}

void TheaterOverlayUI::BuildKeyboardLayout() {
    m_keys.clear();

    // 顶部 PICO 风格拖拽栏（左中拖拽把手 + 右侧重置位置 + 关闭按钮）
    m_kbdDragRect  = RECT{10, 6, 398, 28};
    m_kbdResetRect = RECT{404, 6, 456, 28};
    m_kbdCloseRect = RECT{462, 6, 502, 28};

    struct RowSpec {
        uint16_t scan;
        const wchar_t* norm;
        const wchar_t* shift;
        float weight;
        bool isShift;
        bool isCaps;
        bool isLetter;
    };

    const std::vector<std::vector<RowSpec>> rows = {
        // Row 0: 数字与符号行 + Backspace
        {
            {0x29, L"`", L"~", 1.0f, false, false, false},
            {0x02, L"1", L"!", 1.0f, false, false, false},
            {0x03, L"2", L"@", 1.0f, false, false, false},
            {0x04, L"3", L"#", 1.0f, false, false, false},
            {0x05, L"4", L"$", 1.0f, false, false, false},
            {0x06, L"5", L"%", 1.0f, false, false, false},
            {0x07, L"6", L"^", 1.0f, false, false, false},
            {0x08, L"7", L"&", 1.0f, false, false, false},
            {0x09, L"8", L"*", 1.0f, false, false, false},
            {0x0A, L"9", L"(", 1.0f, false, false, false},
            {0x0B, L"0", L")", 1.0f, false, false, false},
            {0x0C, L"-", L"_", 1.0f, false, false, false},
            {0x0D, L"=", L"+", 1.0f, false, false, false},
            {0x0E, L"Bksp", L"Bksp", 1.85f, false, false, false},
        },
        // Row 1: Tab + QWERTYUIOP + [ ] Backslash
        {
            {0x0F, L"Tab", L"Tab", 1.35f, false, false, false},
            {0x10, L"q", L"Q", 1.0f, false, false, true},
            {0x11, L"w", L"W", 1.0f, false, false, true},
            {0x12, L"e", L"E", 1.0f, false, false, true},
            {0x13, L"r", L"R", 1.0f, false, false, true},
            {0x14, L"t", L"T", 1.0f, false, false, true},
            {0x15, L"y", L"Y", 1.0f, false, false, true},
            {0x16, L"u", L"U", 1.0f, false, false, true},
            {0x17, L"i", L"I", 1.0f, false, false, true},
            {0x18, L"o", L"O", 1.0f, false, false, true},
            {0x19, L"p", L"P", 1.0f, false, false, true},
            {0x1A, L"[", L"{", 1.0f, false, false, false},
            {0x1B, L"]", L"}", 1.0f, false, false, false},
            {0x2B, L"\\", L"|", 1.50f, false, false, false},
        },
        // Row 2: Caps + ASDFGHJKL + ; ' + Enter
        {
            {0x3A, L"Caps", L"Caps", 1.65f, false, true, false},
            {0x1E, L"a", L"A", 1.0f, false, false, true},
            {0x1F, L"s", L"S", 1.0f, false, false, true},
            {0x20, L"d", L"D", 1.0f, false, false, true},
            {0x21, L"f", L"F", 1.0f, false, false, true},
            {0x22, L"g", L"G", 1.0f, false, false, true},
            {0x23, L"h", L"H", 1.0f, false, false, true},
            {0x24, L"j", L"J", 1.0f, false, false, true},
            {0x25, L"k", L"K", 1.0f, false, false, true},
            {0x26, L"l", L"L", 1.0f, false, false, true},
            {0x27, L";", L":", 1.0f, false, false, false},
            {0x28, L"'", L"\"", 1.0f, false, false, false},
            {0x1C, L"Enter", L"Enter", 2.20f, false, false, false},
        },
        // Row 3: Shift + ZXCVBNM + , . / + Shift
        {
            {0x2A, L"Shift", L"SHIFT", 2.15f, true, false, false},
            {0x2C, L"z", L"Z", 1.0f, false, false, true},
            {0x2D, L"x", L"X", 1.0f, false, false, true},
            {0x2E, L"c", L"C", 1.0f, false, false, true},
            {0x2F, L"v", L"V", 1.0f, false, false, true},
            {0x30, L"b", L"B", 1.0f, false, false, true},
            {0x31, L"n", L"N", 1.0f, false, false, true},
            {0x32, L"m", L"M", 1.0f, false, false, true},
            {0x33, L",", L"<", 1.0f, false, false, false},
            {0x34, L".", L">", 1.0f, false, false, false},
            {0x35, L"/", L"?", 1.0f, false, false, false},
            {0x2A, L"Shift", L"SHIFT", 2.70f, true, false, false},
        },
        // Row 4: Esc + Space + 方向键
        {
            {0x01, L"Esc", L"Esc", 1.6f, false, false, false},
            {0x39, L"Space", L"Space", 9.65f, false, false, false},
            {0xE04B, L"<", L"<", 1.2f, false, false, false},
            {0xE04D, L">", L">", 1.2f, false, false, false},
            {0xE053, L"Del", L"Del", 1.2f, false, false, false},
        },
    };

    const int startX = 10;
    const int availW = kKbdWidth - 20;
    const int startY = 34;
    const int rowH = 30;
    const int rowGap = 4;
    const int keyGap = 4;

    for (size_t r = 0; r < rows.size(); ++r) {
        const auto& row = rows[r];
        float sumW = 0.0f;
        for (const auto& k : row) {
            sumW += k.weight;
        }
        const float usableW = static_cast<float>(availW - keyGap * static_cast<int>(row.size() - 1));
        float curX = static_cast<float>(startX);
        const int top = startY + static_cast<int>(r) * (rowH + rowGap);

        for (size_t c = 0; c < row.size(); ++c) {
            const auto& spec = row[c];
            const float w = usableW * (spec.weight / sumW);
            const int x0 = static_cast<int>(std::lround(curX));
            const int x1 = (c + 1 == row.size())
                ? (startX + availW)
                : static_cast<int>(std::lround(curX + w));
            m_keys.push_back({
                RECT{x0, top, x1, top + rowH},
                spec.scan,
                spec.norm,
                spec.shift,
                spec.isShift,
                spec.isCaps,
                spec.isLetter,
            });
            curX += w + static_cast<float>(keyGap);
        }
    }
}

KeyboardHitKind TheaterOverlayUI::HitTestKeyboardUV(float u, float v, int& outKeyIndex) const {
    outKeyIndex = -1;
    if (!m_kbdOpen || u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
        return KeyboardHitKind::None;
    }
    const int px = static_cast<int>(u * static_cast<float>(kKbdWidth));
    const int py = static_cast<int>(v * static_cast<float>(kKbdHeight));

    if (PointInRect(m_kbdCloseRect, px, py)) {
        return KeyboardHitKind::CloseKbd;
    }
    if (PointInRect(m_kbdResetRect, px, py)) {
        return KeyboardHitKind::ResetPos;
    }
    if (PointInRect(m_kbdDragRect, px, py)) {
        return KeyboardHitKind::DragBar;
    }
    for (size_t i = 0; i < m_keys.size(); ++i) {
        if (PointInRect(m_keys[i].rect, px, py)) {
            outKeyIndex = static_cast<int>(i);
            return KeyboardHitKind::Key;
        }
    }
    return KeyboardHitKind::None;
}

void TheaterOverlayUI::SetKeyboardHoverUV(bool visible, float u, float v) {
    int keyIdx = -1;
    const KeyboardHitKind kind = visible ? HitTestKeyboardUV(u, v, keyIdx) : KeyboardHitKind::None;
    if (kind != m_kbdHoverKind || keyIdx != m_kbdHoverKey) {
        m_kbdHoverKind = kind;
        m_kbdHoverKey = keyIdx;
        m_kbdDirty = true;
    }
}

KeyboardHitKind TheaterOverlayUI::ClickKeyboardUV(float u, float v, const KeySendFn& sendFn) {
    int keyIdx = -1;
    const KeyboardHitKind kind = HitTestKeyboardUV(u, v, keyIdx);
    if (kind == KeyboardHitKind::CloseKbd) {
        SetKeyboardOpen(false);
        return kind;
    }
    if (kind != KeyboardHitKind::Key || keyIdx < 0 || static_cast<size_t>(keyIdx) >= m_keys.size()) {
        return kind;
    }

    const VirtualKeyDef& k = m_keys[static_cast<size_t>(keyIdx)];
    if (k.isShift) {
        m_shiftActive = !m_shiftActive;
        m_kbdDirty = true;
        return kind;
    }
    if (k.isCaps) {
        m_capsActive = !m_capsActive;
        m_kbdDirty = true;
        return kind;
    }

    // 字母键：Shift XOR Caps 控制大小写；符号/数字键：仅由 Shift 控制上档符号
    // 统一走 85ms 定时按住队列，兼顾文本输入框与游戏内快捷键监听
    const bool useShift = k.isLetter ? (m_shiftActive ^ m_capsActive) : m_shiftActive;
    EnqueueTimedTap(k.scanCode, useShift, sendFn);

    // 单次粘滞 Shift 在敲击任意字符后自动回落
    if (m_shiftActive) {
        m_shiftActive = false;
        m_kbdDirty = true;
    }
    return kind;
}

bool TheaterOverlayUI::RenderDockIfDirty() {
    if (!m_dockDirty || !m_dockPixels || !m_dockDc) {
        return false;
    }
    DrawDock();
    m_dockDirty = false;
    return true;
}

bool TheaterOverlayUI::RenderKeyboardIfDirty() {
    if (!m_kbdDirty || !m_kbdPixels || !m_kbdDc) {
        return false;
    }
    DrawKeyboard();
    m_kbdDirty = false;
    return true;
}

void TheaterOverlayUI::DrawDock() {
    // 整张画布完全透明，不做任何大底板，确保每个圆形按钮独立悬浮
    std::memset(m_dockPixels, 0, static_cast<size_t>(kDockWidth * kDockHeight) * sizeof(uint32_t));

    // 1. 绘制上方滚动区内的独立圆形快捷键按钮
    for (size_t i = 0; i < m_shortcuts.size(); ++i) {
        const int cy = static_cast<int>(std::lround(
            static_cast<float>(kScrollTop + kCircleRadius + 6)
            + static_cast<float>(i) * static_cast<float>(kItemPitch)
            - m_dockScrollPx));
        if (cy + kCircleRadius < kScrollTop || cy - kCircleRadius > kScrollBottom) {
            continue;
        }
        const bool hovered = (m_dockHoverIdx == static_cast<int>(i));
        const bool active = m_shortcuts[i].active;
        DrawFrostedCircle(
            m_dockPixels, kDockWidth, kDockHeight,
            kCircleCx, cy, kCircleRadius, kScrollTop, kScrollBottom, hovered, active);

        const COLORREF textColor = active ? RGB(245, 255, 250) : RGB(236, 244, 255);
        DrawAdaptiveTextInCircle(
            m_dockDc, m_dockPixels, kDockWidth, kDockHeight,
            kCircleCx, cy, kCircleRadius, kScrollTop, kScrollBottom,
            m_shortcuts[i].item.label, m_fonts, textColor);
    }

    // 若列表可滚动，在最左侧绘制极简悬浮滚动指示条
    const float maxScroll = GetDockMaxScroll();
    if (maxScroll > 1.0f) {
        const int trackTop = kScrollTop + 12;
        const int trackBot = kScrollBottom - 12;
        const int trackH = trackBot - trackTop;
        const float ratio = m_dockScrollPx / maxScroll;
        const int thumbH = std::max(36, trackH / 3);
        const int thumbY = trackTop + static_cast<int>(ratio * static_cast<float>(trackH - thumbH));
        DrawRoundedRect(
            m_dockPixels, kDockWidth, kDockHeight,
            RECT{4, trackTop, 9, trackBot}, 2.5f, 120, 145, 175, 70, false, 0, 0, 0, 0);
        DrawRoundedRect(
            m_dockPixels, kDockWidth, kDockHeight,
            RECT{4, thumbY, 9, thumbY + thumbH}, 2.5f, 150, 220, 255, 210, false, 0, 0, 0, 0);
    }

    // 2. 绘制底部固定锚定的「键盘」专属圆形按钮（不随上方列表滚动消失）
    const bool kbdHovered = (m_dockHoverIdx == -2);
    DrawFrostedCircle(
        m_dockPixels, kDockWidth, kDockHeight,
        kCircleCx, kKeyboardBtnCy, kCircleRadius, 0, kDockHeight, kbdHovered, m_kbdOpen);
    DrawAdaptiveTextInCircle(
        m_dockDc, m_dockPixels, kDockWidth, kDockHeight,
        kCircleCx, kKeyboardBtnCy, kCircleRadius, 0, kDockHeight,
        L"\x952E\x76D8", m_fonts, m_kbdOpen ? RGB(245, 255, 250) : RGB(236, 244, 255));
}

void TheaterOverlayUI::DrawKeyboard() {
    std::memset(m_kbdPixels, 0, static_cast<size_t>(kKbdWidth * kKbdHeight) * sizeof(uint32_t));

    // 圆角磨砂玻璃悬浮键盘主体底板
    DrawRoundedRect(
        m_kbdPixels, kKbdWidth, kKbdHeight,
        RECT{1, 1, kKbdWidth - 1, kKbdHeight - 1}, 14.0f,
        18, 26, 40, 232, true, 110, 165, 220, 195);

    // 顶部 PICO 风格拖拽把手条
    const bool dragHot = m_kbdDragging || (m_kbdHoverKind == KeyboardHitKind::DragBar);
    DrawRoundedRect(
        m_kbdPixels, kKbdWidth, kKbdHeight,
        m_kbdDragRect, 8.0f,
        dragHot ? 46 : 30, dragHot ? 86 : 44, dragHot ? 136 : 68, 220,
        true, dragHot ? 135 : 95, dragHot ? 215 : 135, 255, 200);
    DrawCenteredGdiTextInRect(
        m_kbdDc, m_kbdPixels, kKbdWidth, kKbdHeight,
        m_kbdDragRect,
        m_kbdDragging
            ? L"\x2501\x2501 \x6B63\x5728\x62D6\x52A8\x952E\x76D8\xFF08\x6447\x6746\x8C03\x8FDC\x8FD1\xFF09 \x2501\x2501"
            : L"\x2501\x2501 \x6309\x4F4F\x6B64\x5904\x62D6\x52A8\x952E\x76D8\x4F4D\x7F6E \x2501\x2501",
        m_kbdSmallFont, RGB(222, 238, 255));

    // 右上角「重置」与「×」按钮
    const bool resetHot = (m_kbdHoverKind == KeyboardHitKind::ResetPos);
    DrawRoundedRect(
        m_kbdPixels, kKbdWidth, kKbdHeight,
        m_kbdResetRect, 6.0f,
        resetHot ? 58 : 34, resetHot ? 96 : 52, resetHot ? 140 : 76, 224,
        true, 120, 175, 220, 180);
    DrawCenteredGdiTextInRect(
        m_kbdDc, m_kbdPixels, kKbdWidth, kKbdHeight,
        m_kbdResetRect, L"\x91CD\x7F6E", m_kbdSmallFont, RGB(230, 242, 255));

    const bool closeHot = (m_kbdHoverKind == KeyboardHitKind::CloseKbd);
    DrawRoundedRect(
        m_kbdPixels, kKbdWidth, kKbdHeight,
        m_kbdCloseRect, 6.0f,
        closeHot ? 168 : 112, closeHot ? 54 : 42, closeHot ? 64 : 52, 232,
        true, 235, 130, 140, 200);
    DrawCenteredGdiTextInRect(
        m_kbdDc, m_kbdPixels, kKbdWidth, kKbdHeight,
        m_kbdCloseRect, L"X", m_kbdSmallFont, RGB(255, 240, 240));

    // 绘制 5 行键帽
    for (size_t i = 0; i < m_keys.size(); ++i) {
        const auto& k = m_keys[i];
        const bool hovered = (m_kbdHoverKind == KeyboardHitKind::Key && m_kbdHoverKey == static_cast<int>(i));
        const bool toggled = (k.isShift && m_shiftActive) || (k.isCaps && m_capsActive);

        const uint8_t r = toggled ? 32 : (hovered ? 58 : 34);
        const uint8_t g = toggled ? 126 : (hovered ? 96 : 48);
        const uint8_t b = toggled ? 98 : (hovered ? 148 : 72);
        const uint8_t br = toggled ? 105 : (hovered ? 130 : 88);
        const uint8_t bg = toggled ? 240 : (hovered ? 215 : 118);
        const uint8_t bb = toggled ? 200 : (hovered ? 255 : 156);

        DrawRoundedRect(
            m_kbdPixels, kKbdWidth, kKbdHeight,
            k.rect, 6.0f, r, g, b, 232, true, br, bg, bb, 195);

        const bool showUpper = k.isLetter ? (m_shiftActive ^ m_capsActive) : m_shiftActive;
        const wchar_t* label = showUpper ? k.shiftedLabel : k.normalLabel;
        HFONT f = (std::wcslen(label) > 2) ? m_kbdSmallFont : m_kbdKeyFont;
        DrawCenteredGdiTextInRect(
            m_kbdDc, m_kbdPixels, kKbdWidth, kKbdHeight,
            k.rect, label, f, RGB(240, 246, 255));
    }
}

} // namespace bf1vr
