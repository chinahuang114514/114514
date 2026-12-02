#include "d2d_theme.h"

#include <cmath>
#include <cwchar>
#include <iterator>

namespace smartp::ui {

namespace {

constexpr float kPi = 3.14159265358979323846f;

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

IDWriteTextFormat* CreateTextFormat(IDWriteFactory* factory,
                                    const wchar_t* fontFamily,
                                    float fontSize,
                                    DWRITE_FONT_WEIGHT weight,
                                    DWRITE_TEXT_ALIGNMENT textAlign,
                                    DWRITE_PARAGRAPH_ALIGNMENT paraAlign,
                                    bool singleLineEllipsis) {
    if (factory == nullptr) {
        return nullptr;
    }
    IDWriteTextFormat* fmt = nullptr;
    const HRESULT hr = factory->CreateTextFormat(
        fontFamily,
        nullptr,
        weight,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        fontSize,
        L"zh-CN",
        &fmt);
    if (FAILED(hr) || fmt == nullptr) {
        return nullptr;
    }

    fmt->SetTextAlignment(textAlign);
    fmt->SetParagraphAlignment(paraAlign);
    if (singleLineEllipsis) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        IDWriteInlineObject* ellipsis = nullptr;
        if (SUCCEEDED(factory->CreateEllipsisTrimmingSign(fmt, &ellipsis)) && ellipsis != nullptr) {
            DWRITE_TRIMMING trimming{};
            trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
            fmt->SetTrimming(&trimming, ellipsis);
            ellipsis->Release();
        }
    }
    return fmt;
}

ID2D1StrokeStyle* CreateRoundStrokeStyle(ID2D1RenderTarget* rt) {
    ID2D1Factory* factory = nullptr;
    rt->GetFactory(&factory);
    if (factory == nullptr) {
        return nullptr;
    }
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND);
    ID2D1StrokeStyle* style = nullptr;
    factory->CreateStrokeStyle(props, nullptr, 0, &style);
    factory->Release();
    return style;
}

}  // namespace

bool Typography::Create(IDWriteFactory* factory) {
    Release();
    if (factory == nullptr) {
        return false;
    }

    const wchar_t* kCnFont = L"Microsoft YaHei UI";
    const wchar_t* kEnFont = L"Bahnschrift Condensed";

    brand = CreateTextFormat(factory, kCnFont, 25.0f, DWRITE_FONT_WEIGHT_BOLD,
                             DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    brandCompact = CreateTextFormat(factory, kEnFont, 15.0f, DWRITE_FONT_WEIGHT_BOLD,
                                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    masterTitle = CreateTextFormat(factory, kCnFont, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                   DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    masterSub = CreateTextFormat(factory, kCnFont, 12.0f, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    ruleName = CreateTextFormat(factory, kCnFont, 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    ruleDesc = CreateTextFormat(factory, kCnFont, 12.0f, DWRITE_FONT_WEIGHT_NORMAL,
                                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    requirement = CreateTextFormat(factory, kCnFont, 12.0f, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    badge = CreateTextFormat(factory, kCnFont, 10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                             DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    button = CreateTextFormat(factory, kCnFont, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    footerKeycap = CreateTextFormat(factory, kCnFont, 10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                    DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

    return brand && brandCompact && masterTitle && masterSub &&
           ruleName && ruleDesc && requirement && badge && button && footerKeycap;
}

void Typography::Release() {
    SafeRelease(brand);
    SafeRelease(brandCompact);
    SafeRelease(masterTitle);
    SafeRelease(masterSub);
    SafeRelease(ruleName);
    SafeRelease(ruleDesc);
    SafeRelease(requirement);
    SafeRelease(badge);
    SafeRelease(button);
    SafeRelease(footerKeycap);
}

std::wstring Utf8ToWide(const char* utf8) {
    if (utf8 == nullptr || utf8[0] == '\0') {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (needed <= 1) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), needed);
    return out;
}

float MeasureTextWidth(IDWriteFactory* dwFactory,
                       IDWriteTextFormat* fmt,
                       const wchar_t* text,
                       float maxWidth,
                       float maxHeight) {
    if (dwFactory == nullptr || fmt == nullptr || text == nullptr || text[0] == L'\0') {
        return 0.0f;
    }
    IDWriteTextLayout* layout = nullptr;
    const UINT32 len = static_cast<UINT32>(std::wcslen(text));
    const HRESULT hr = dwFactory->CreateTextLayout(text, len, fmt, maxWidth, maxHeight, &layout);
    if (FAILED(hr) || layout == nullptr) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    float width = 0.0f;
    if (SUCCEEDED(layout->GetMetrics(&metrics))) {
        width = metrics.widthIncludingTrailingWhitespace;
    }
    layout->Release();
    return width;
}

void DrawTextRect(ID2D1RenderTarget* rt,
                  IDWriteFactory* dwFactory,
                  IDWriteTextFormat* fmt,
                  const wchar_t* text,
                  const D2D1_RECT_F& rect,
                  ID2D1Brush* brush) {
    if (rt == nullptr || dwFactory == nullptr || fmt == nullptr || brush == nullptr ||
        text == nullptr || text[0] == L'\0') {
        return;
    }
    const float w = std::max(0.0f, rect.right - rect.left);
    const float h = std::max(0.0f, rect.bottom - rect.top);
    if (w <= 0.5f || h <= 0.5f) {
        return;
    }
    IDWriteTextLayout* layout = nullptr;
    const UINT32 len = static_cast<UINT32>(std::wcslen(text));
    if (SUCCEEDED(dwFactory->CreateTextLayout(text, len, fmt, w, h, &layout)) && layout != nullptr) {
        rt->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        layout->Release();
    }
}

void DrawDropShadow(ID2D1RenderTarget* rt,
                    const D2D1_RECT_F& cardRect,
                    float radius,
                    ID2D1SolidColorBrush* brush) {
    if (rt == nullptr || brush == nullptr) {
        return;
    }
    struct ShadowLayer {
        float spread;
        float dy;
        float alpha;
    };
    static constexpr ShadowLayer kLayers[] = {
        {11.0f, 5.2f, 0.010f},
        {9.5f,  4.6f, 0.014f},
        {8.0f,  4.0f, 0.018f},
        {6.6f,  3.4f, 0.024f},
        {5.3f,  2.8f, 0.030f},
        {4.1f,  2.3f, 0.038f},
        {3.0f,  1.8f, 0.048f},
        {2.0f,  1.3f, 0.060f},
        {1.1f,  0.8f, 0.075f},
        {0.4f,  0.4f, 0.095f},
    };
    for (const auto& layer : kLayers) {
        const D2D1_RECT_F r = D2D1::RectF(
            cardRect.left - layer.spread,
            cardRect.top - layer.spread * 0.55f + layer.dy,
            cardRect.right + layer.spread,
            cardRect.bottom + layer.spread * 0.90f + layer.dy);
        brush->SetColor(D2D1::ColorF(0.025f, 0.020f, 0.016f, layer.alpha));
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(r, radius + layer.spread * 0.50f, radius + layer.spread * 0.50f),
            brush);
    }
}

void DrawCutPlate(ID2D1RenderTarget* rt, ID2D1Factory* factory, const D2D1_RECT_F& rect,
                  float cut, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& border,
                  ID2D1SolidColorBrush* brush, ID2D1Brush* surface) {
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(factory->CreatePathGeometry(&geometry))) {
        return;
    }
    ID2D1GeometrySink* sink = nullptr;
    if (SUCCEEDED(geometry->Open(&sink))) {
        const D2D1_POINT_2F corners[] = {
            {rect.right, rect.top},
            {rect.right, rect.bottom - cut},
            {rect.right - cut, rect.bottom},
            {rect.left, rect.bottom},
            {rect.left, rect.top + cut},
        };
        sink->BeginFigure({rect.left + cut, rect.top}, D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLines(corners, static_cast<UINT32>(std::size(corners)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) {
            brush->SetColor(fill);
            rt->FillGeometry(geometry, surface != nullptr ? surface : brush);
            brush->SetColor(border);
            rt->DrawGeometry(geometry, brush, 1.0f);
        }
    }
    SafeRelease(sink);
    SafeRelease(geometry);
}

void DrawCommandMark(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect, ID2D1SolidColorBrush* brush) {
    const float size = rect.right - rect.left;
    const auto point = [&](float x, float y) {
        return D2D1::Point2F(rect.left + size * x, rect.top + size * y);
    };
    const D2D1_POINT_2F rim[] = {
        point(0.26f, 0.03f), point(0.74f, 0.03f), point(0.97f, 0.26f),
        point(0.97f, 0.74f), point(0.74f, 0.97f), point(0.26f, 0.97f),
        point(0.03f, 0.74f), point(0.03f, 0.26f),
    };
    brush->SetColor(Palette::kBrass);
    for (size_t i = 0; i < std::size(rim); ++i) {
        rt->DrawLine(rim[i], rim[(i + 1) % std::size(rim)], brush, 1.0f);
    }
    const float stroke = size * 0.067f;
    rt->DrawLine(point(0.33f, 0.72f), point(0.33f, 0.29f), brush, stroke);
    rt->DrawLine(point(0.33f, 0.29f), point(0.64f, 0.29f), brush, stroke);
    rt->DrawLine(point(0.64f, 0.29f), point(0.71f, 0.39f), brush, stroke);
    rt->DrawLine(point(0.71f, 0.39f), point(0.64f, 0.49f), brush, stroke);
    rt->DrawLine(point(0.64f, 0.49f), point(0.33f, 0.49f), brush, stroke);
    rt->DrawLine(point(0.49f, 0.72f), point(0.70f, 0.72f), brush, 1.0f);
}

void DrawPillBadge(ID2D1RenderTarget* rt,
                   IDWriteFactory* dwFactory,
                   IDWriteTextFormat* fmt,
                   const D2D1_RECT_F& rect,
                   const wchar_t* text,
                   const D2D1_COLOR_F& fill,
                   const D2D1_COLOR_F& border,
                   const D2D1_COLOR_F& textColor,
                   ID2D1SolidColorBrush* brush) {
    if (rt == nullptr || dwFactory == nullptr || fmt == nullptr || brush == nullptr || text == nullptr) {
        return;
    }
    const float radius = 1.5f;
    brush->SetColor(fill);
    rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush);

    const D2D1_RECT_F bRect = D2D1::RectF(
        rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f, rect.bottom - 0.5f);
    brush->SetColor(border);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(bRect, radius - 0.5f, radius - 0.5f), brush, 0.9f);

    // Shift baseline slightly up by 0.5 DIP for visual optical centering in small YaHei UI badges.
    const D2D1_RECT_F textRect = D2D1::RectF(rect.left + 2.0f, rect.top - 0.5f, rect.right - 2.0f, rect.bottom - 0.5f);
    brush->SetColor(textColor);
    DrawTextRect(rt, dwFactory, fmt, text, textRect, brush);
}

void DrawPillButton(ID2D1RenderTarget* rt,
                    IDWriteFactory* dwFactory,
                    IDWriteTextFormat* fmt,
                    const D2D1_RECT_F& rect,
                    const wchar_t* text,
                    float hoverT,
                    bool pressed,
                    bool dangerStyle,
                    ID2D1SolidColorBrush* brush) {
    if (rt == nullptr || dwFactory == nullptr || fmt == nullptr || brush == nullptr || text == nullptr) {
        return;
    }
    const float radius = 1.5f;

    D2D1_COLOR_F fill;
    D2D1_COLOR_F border;
    D2D1_COLOR_F txt;
    if (dangerStyle) {
        fill   = LerpColor(Palette::kCrimsonFill, Palette::kCrimsonFillHover, hoverT);
        border = LerpColor(Palette::kCrimsonBorder, WithAlpha(Palette::kCrimsonBright, 0.85f), hoverT);
        txt    = LerpColor(HexRgb(0xFFCAA2u), HexRgb(0xFFF1D7u), hoverT);
        if (pressed) {
            fill = WithAlpha(Palette::kCrimson, 0.38f);
        }
    } else {
        fill   = LerpColor(HexRgba(0xFFFFFF10u), HexRgba(0xFFFFFF22u), hoverT);
        border = LerpColor(HexRgba(0xFFFFFF1Cu), HexRgba(0xFFFFFF3Cu), hoverT);
        txt    = LerpColor(Palette::kTextSecondary, Palette::kTextPrimary, hoverT);
        if (pressed) {
            fill = HexRgba(0xFFFFFF2Cu);
        }
    }

    brush->SetColor(fill);
    rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush);

    const D2D1_RECT_F bRect = D2D1::RectF(
        rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f, rect.bottom - 0.5f);
    brush->SetColor(border);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(bRect, radius - 0.5f, radius - 0.5f), brush, 1.0f);

    const D2D1_RECT_F textRect = D2D1::RectF(rect.left + 4.0f, rect.top - 0.5f, rect.right - 4.0f, rect.bottom - 0.5f);
    brush->SetColor(txt);
    DrawTextRect(rt, dwFactory, fmt, text, textRect, brush);
}

void DrawChevronButton(ID2D1RenderTarget* rt,
                       const D2D1_RECT_F& rect,
                       float collapseT,
                       float hoverT,
                       bool pressed,
                       ID2D1SolidColorBrush* brush) {
    if (rt == nullptr || brush == nullptr) {
        return;
    }
    const float radius = 2.0f;
    D2D1_COLOR_F fill = LerpColor(HexRgba(0xFFFFFF0Cu), HexRgba(0xFFFFFF20u), hoverT);
    if (pressed) {
        fill = HexRgba(0xFFFFFF2Eu);
    }
    const D2D1_COLOR_F border = LerpColor(HexRgba(0xFFFFFF18u), HexRgba(0xFFFFFF38u), hoverT);

    brush->SetColor(fill);
    rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush);

    const D2D1_RECT_F bRect = D2D1::RectF(
        rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f, rect.bottom - 0.5f);
    brush->SetColor(border);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(bRect, radius - 0.5f, radius - 0.5f), brush, 1.0f);

    // Draw crisp vector chevron rotating smoothly from up (^, expanded) to down (v, collapsed).
    const D2D1_POINT_2F center = D2D1::Point2F(
        (rect.left + rect.right) * 0.5f,
        (rect.top + rect.bottom) * 0.5f);
    const float angleRad = std::clamp(collapseT, 0.0f, 1.0f) * kPi;
    const float cosA = std::cos(angleRad);
    const float sinA = std::sin(angleRad);

    auto rotatePt = [&](float lx, float ly) -> D2D1_POINT_2F {
        return D2D1::Point2F(
            center.x + lx * cosA - ly * sinA,
            center.y + lx * sinA + ly * cosA);
    };

    const D2D1_POINT_2F pLeft  = rotatePt(-4.2f, 1.8f);
    const D2D1_POINT_2F pApex  = rotatePt(0.0f, -2.2f);
    const D2D1_POINT_2F pRight = rotatePt(4.2f, 1.8f);

    ID2D1StrokeStyle* stroke = CreateRoundStrokeStyle(rt);
    brush->SetColor(LerpColor(Palette::kTextSecondary, Palette::kTextPrimary, hoverT));
    rt->DrawLine(pLeft, pApex, brush, 1.8f, stroke);
    rt->DrawLine(pApex, pRight, brush, 1.8f, stroke);
    SafeRelease(stroke);
}

void DrawMenuCheckbox(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect,
                      float animT, bool dimmed, const D2D1_COLOR_F& onColor,
                      ID2D1SolidColorBrush* brush) {
    const float t = std::clamp(animT, 0.0f, 1.0f);
    const float active = dimmed ? t * 0.32f : t;
    const auto metal = LerpColor(Palette::kPanelBorder, onColor, active);
    brush->SetColor(Palette::kPanel);
    rt->FillRectangle(rect, brush);
    brush->SetColor(metal);
    rt->DrawRectangle(rect, brush, 1.0f);
    const auto inner = D2D1::RectF(rect.left + 2.5f, rect.top + 2.5f,
                                  rect.right - 2.5f, rect.bottom - 2.5f);
    brush->SetColor(LerpColor(Palette::kCardBg, onColor, active * 0.83f));
    rt->FillRectangle(inner, brush);
    if (t > 0.0f) {
        const float w = rect.right - rect.left;
        const float h = rect.bottom - rect.top;
        const auto left = D2D1::Point2F(rect.left + w * 0.25f, rect.top + h * 0.51f);
        const auto joint = D2D1::Point2F(rect.left + w * 0.43f, rect.top + h * 0.67f);
        const auto right = D2D1::Point2F(rect.left + w * 0.75f, rect.top + h * 0.33f);
        const auto mark = dimmed ? Palette::kTextSecondary : Palette::kPanel;
        brush->SetColor(WithAlpha(mark, t));
        rt->DrawLine(left, joint, brush, 2.0f);
        rt->DrawLine(joint, right, brush, 2.0f);
    }
}

D2D1_RECT_F ScrollThumbRect(const D2D1_RECT_F& track,
                            float contentHeight, float viewportHeight, float scrollOffset) {
    const float trackHeight = track.bottom - track.top;
    if (trackHeight <= 0.0f || contentHeight <= viewportHeight + 1.0f) {
        return track;
    }
    const float ratio = std::clamp(viewportHeight / contentHeight, 0.05f, 1.0f);
    const float thumbHeight = std::min(trackHeight, std::max(28.0f, trackHeight * ratio));
    const float fraction = std::clamp(scrollOffset / (contentHeight - viewportHeight), 0.0f, 1.0f);
    const float top = track.top + (trackHeight - thumbHeight) * fraction;
    return D2D1::RectF(track.left, top, track.right, top + thumbHeight);
}

void DrawThinScrollbar(ID2D1RenderTarget* rt,
                       const D2D1_RECT_F& trackRect,
                       float contentHeight,
                       float viewportHeight,
                       float scrollOffset,
                       float hoverT,
                       bool dragging,
                       ID2D1SolidColorBrush* brush) {
    if (rt == nullptr || brush == nullptr || contentHeight <= viewportHeight + 1.0f) {
        return;
    }

    const float trackW = trackRect.right - trackRect.left;
    const float trackH = trackRect.bottom - trackRect.top;
    if (trackH <= 4.0f) {
        return;
    }
    const float r = trackW * 0.5f;

    // Track capsule.
    brush->SetColor(Palette::kScrollTrack);
    rt->FillRoundedRectangle(D2D1::RoundedRect(trackRect, r, r), brush);

    const auto thumbRect = ScrollThumbRect(trackRect, contentHeight, viewportHeight, scrollOffset);
    const D2D1_COLOR_F thumbCol = dragging
        ? Palette::kScrollThumbHover
        : LerpColor(Palette::kScrollThumb, Palette::kScrollThumbHover, hoverT);
    brush->SetColor(thumbCol);
    rt->FillRoundedRectangle(D2D1::RoundedRect(thumbRect, r, r), brush);
}

}  // namespace smartp::ui
