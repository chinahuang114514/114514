#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace smartp::ui {

constexpr D2D1_COLOR_F HexRgba(uint32_t rrggbbaa) {
    return D2D1_COLOR_F{
        static_cast<float>((rrggbbaa >> 24) & 0xFFu) / 255.0f,
        static_cast<float>((rrggbbaa >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((rrggbbaa >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(rrggbbaa & 0xFFu) / 255.0f,
    };
}

constexpr D2D1_COLOR_F HexRgb(uint32_t rrggbb, float alpha = 1.0f) {
    return D2D1_COLOR_F{
        static_cast<float>((rrggbb >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((rrggbb >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(rrggbb & 0xFFu) / 255.0f,
        alpha,
    };
}

inline D2D1_COLOR_F WithAlpha(const D2D1_COLOR_F& c, float alpha) {
    return D2D1_COLOR_F{c.r, c.g, c.b, alpha};
}

inline D2D1_COLOR_F LerpColor(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
    const float k = std::clamp(t, 0.0f, 1.0f);
    return D2D1_COLOR_F{
        a.r + (b.r - a.r) * k,
        a.g + (b.g - a.g) * k,
        a.b + (b.b - a.b) * k,
        a.a + (b.a - a.a) * k,
    };
}

inline float EaseOutCubic(float t) {
    const float x = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - x * x * x;
}

inline float ApproachExp(float current, float target, float dt, float speed) {
    const float diff = target - current;
    if (std::fabs(diff) <= 0.0015f) {
        return target;
    }
    const float factor = 1.0f - std::exp(-speed * dt);
    return current + diff * factor;
}

// Warm charcoal, steel and brass. Amber and red are reserved for state.
struct Palette {
    static constexpr auto kPanel = HexRgb(0x171614u);
    static constexpr auto kHeader = HexRgb(0x27231Eu);
    static constexpr auto kHeaderEdge = HexRgb(0x40372Bu);
    static constexpr auto kHeaderInset = HexRgb(0x211E1Au);
    static constexpr auto kBgFooter = HexRgb(0x191816u);
    static constexpr auto kCardBg = HexRgb(0x252625u);
    static constexpr auto kCardHover = HexRgb(0x32302Bu);
    static constexpr auto kCardPress = HexRgb(0x40372Bu);
    static constexpr auto kPanelBorder = HexRgb(0x846B47u);
    static constexpr auto kCardBorder = HexRgb(0x3F403Bu);
    static constexpr auto kDivider = HexRgb(0x544936u);
    static constexpr auto kBrass = HexRgb(0xD1A66Cu);
    static constexpr auto kAmber = HexRgb(0xD09350u);
    static constexpr auto kAmberText = HexRgb(0xF2BA7Au);
    static constexpr auto kAmberFill = HexRgb(0x392A1Du);
    static constexpr auto kAmberBorder = HexRgb(0x7E5937u);
    static constexpr auto kCrimson = HexRgb(0xD98C81u);
    static constexpr auto kCrimsonBright = HexRgb(0xD98C81u);
    static constexpr auto kCrimsonFill = HexRgb(0x30211Eu);
    static constexpr auto kCrimsonFillHover = HexRgb(0x452C27u);
    static constexpr auto kCrimsonBorder = HexRgb(0x735047u);
    static constexpr auto kTextPrimary = HexRgb(0xF2E9D8u);
    static constexpr auto kTextSecondary = HexRgb(0xC5B8A2u);
    static constexpr auto kKeycapFill = HexRgb(0x292623u);
    static constexpr auto kKeycapBorder = HexRgb(0x605445u);
    static constexpr auto kScrollTrack = HexRgb(0x362F26u);
    static constexpr auto kScrollThumb = HexRgb(0x89714Eu);
    static constexpr auto kScrollThumbHover = HexRgb(0xD1A66Cu);
};

// Layout geometry tokens in DIPs (logical pixels).
struct Metrics {
    static constexpr float kShadowPad          = 14.0f;

    static constexpr float kExpandedWidth      = 404.0f;
    static constexpr float kExpandedHeight     = 748.0f;
    static constexpr float kMinExpandedHeight  = 360.0f;

    static constexpr float kCollapsedWidth     = 236.0f;
    static constexpr float kCollapsedHeight    = 42.0f;

    static constexpr float kPanelRadius        = 3.0f;
    static constexpr float kCardRadius         = 2.0f;
    static constexpr float kPillRadius         = 9.0f;

    static constexpr float kHeaderHeight       = 76.0f;
    static constexpr float kMasterCardHeight   = 63.0f;
    static constexpr float kFooterHeight       = 37.0f;

    static constexpr float kPadX               = 15.0f;
    static constexpr float kTabsHeight         = 31.0f;
    static constexpr float kSectionGap         = 8.0f;
    static constexpr float kRowHeightNormal    = 54.0f;
    static constexpr float kRowHeightWithRequirement  = 76.0f;
    static constexpr float kRowGap             = 3.0f;

    static constexpr float kScrollbarWidth     = 4.5f;
    static constexpr float kScrollbarGutter    = 10.0f;

    static constexpr float kMasterToggleW      = 28.0f;
    static constexpr float kMasterToggleH      = 28.0f;
    static constexpr float kRuleToggleW        = 23.0f;
    static constexpr float kRuleToggleH        = 23.0f;
};

struct Typography {
    IDWriteTextFormat* brand          = nullptr;
    IDWriteTextFormat* brandCompact   = nullptr;
    IDWriteTextFormat* masterTitle    = nullptr;
    IDWriteTextFormat* masterSub      = nullptr;
    IDWriteTextFormat* ruleName       = nullptr;
    IDWriteTextFormat* ruleDesc       = nullptr;
    IDWriteTextFormat* requirement = nullptr;
    IDWriteTextFormat* badge          = nullptr;
    IDWriteTextFormat* button         = nullptr;
    IDWriteTextFormat* footerKeycap   = nullptr;

    bool Create(IDWriteFactory* factory);
    void Release();
};

// Utility helpers implemented in d2d_widgets.cpp
std::wstring Utf8ToWide(const char* utf8);

float MeasureTextWidth(IDWriteFactory* dwFactory,
                       IDWriteTextFormat* fmt,
                       const wchar_t* text,
                       float maxWidth,
                       float maxHeight);

void DrawTextRect(ID2D1RenderTarget* rt,
                  IDWriteFactory* dwFactory,
                  IDWriteTextFormat* fmt,
                  const wchar_t* text,
                  const D2D1_RECT_F& rect,
                  ID2D1Brush* brush);

// Custom Direct2D widget primitives implemented in d2d_widgets.cpp
void DrawDropShadow(ID2D1RenderTarget* rt,
                    const D2D1_RECT_F& cardRect,
                    float radius,
                    ID2D1SolidColorBrush* brush);

void DrawCutPlate(ID2D1RenderTarget* rt, ID2D1Factory* factory, const D2D1_RECT_F& rect,
                  float cut, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border,
                  ID2D1SolidColorBrush* brush, ID2D1Brush* surface = nullptr);

void DrawCommandMark(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect, ID2D1SolidColorBrush* brush);

void DrawPillBadge(ID2D1RenderTarget* rt,
                   IDWriteFactory* dwFactory,
                   IDWriteTextFormat* fmt,
                   const D2D1_RECT_F& rect,
                   const wchar_t* text,
                   const D2D1_COLOR_F& fill,
                   const D2D1_COLOR_F& border,
                   const D2D1_COLOR_F& textColor,
                   ID2D1SolidColorBrush* brush);

void DrawPillButton(ID2D1RenderTarget* rt,
                    IDWriteFactory* dwFactory,
                    IDWriteTextFormat* fmt,
                    const D2D1_RECT_F& rect,
                    const wchar_t* text,
                    float hoverT,
                    bool pressed,
                    bool dangerStyle,
                    ID2D1SolidColorBrush* brush);

void DrawChevronButton(ID2D1RenderTarget* rt,
                       const D2D1_RECT_F& rect,
                       float collapseT,
                       float hoverT,
                       bool pressed,
                       ID2D1SolidColorBrush* brush);

void DrawMenuCheckbox(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect,
                      float animT,
                      bool dimmed,
                      const D2D1_COLOR_F& onColor,
                      ID2D1SolidColorBrush* brush);

D2D1_RECT_F ScrollThumbRect(const D2D1_RECT_F& track,
                            float contentHeight, float viewportHeight, float scrollOffset);

void DrawThinScrollbar(ID2D1RenderTarget* rt,
                       const D2D1_RECT_F& trackRect,
                       float contentHeight,
                       float viewportHeight,
                       float scrollOffset,
                       float hoverT,
                       bool dragging,
                       ID2D1SolidColorBrush* brush);

}  // namespace smartp::ui
