#include "smartp/overlay_ui.h"
#include "smartp/toggles.h"
#include "d2d_theme.h"

#include <dwmapi.h>
#include <objbase.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace smartp {

namespace {

using namespace smartp::ui;

constexpr wchar_t kOverlayClassName[] = L"SmartP_OverlayWnd_v2";
constexpr UINT_PTR kTimerAnimId       = 1;
constexpr UINT_PTR kTimerSyncId       = 2;
constexpr int kHotkeyToggleId         = 0x5350;  // 'SP'
constexpr UINT kMsgApplyVisible       = WM_APP + 101;
constexpr UINT kMsgApplyCollapsed     = WM_APP + 102;
constexpr UINT kMsgRequestQuit        = WM_APP + 103;
constexpr UINT kMsgPresent            = WM_APP + 104;

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr != nullptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool PointInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

class ScopedOverlayDpi {
public:
    ScopedOverlayDpi() {
        const HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32 != nullptr) {
            setContext_ = reinterpret_cast<SetContext>(GetProcAddress(user32, "SetThreadDpiAwarenessContext"));
            if (setContext_ != nullptr) {
                previous_ = setContext_(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
                if (previous_ == nullptr) {
                    previous_ = setContext_(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
                }
            }
        }
    }

    ~ScopedOverlayDpi() {
        if (previous_ != nullptr) {
            setContext_(previous_);
        }
    }

private:
    using SetContext = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    SetContext setContext_ = nullptr;
    DPI_AWARENESS_CONTEXT previous_ = nullptr;
};

float QueryDpiScaleForWindow(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != nullptr && hwnd != nullptr) {
        auto fn = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(user32, "GetDpiForWindow"));
        if (fn != nullptr) {
            const UINT dpi = fn(hwnd);
            if (dpi >= 72 && dpi <= 480) {
                return static_cast<float>(dpi) / 96.0f;
            }
        }
    }
    HDC screenDc = GetDC(nullptr);
    float scale = 1.0f;
    if (screenDc != nullptr) {
        const int dpiX = GetDeviceCaps(screenDc, LOGPIXELSX);
        if (dpiX >= 72 && dpiX <= 480) {
            scale = static_cast<float>(dpiX) / 96.0f;
        }
        ReleaseDC(nullptr, screenDc);
    }
    return scale;
}

constexpr std::array<RuleGroup, 4> kMenuGroups = {
    RuleGroup::Core, RuleGroup::General, RuleGroup::Team, RuleGroup::Identity
};

constexpr size_t kPriorityTab = 0;
constexpr size_t kMenuTabCount = 1 + kMenuGroups.size();
constexpr float kPriorityRowHeight = 69.0f;

struct PriorityChoice {
    const wchar_t* name;
    const wchar_t* options[2];
    bool ToggleState::* field;
    bool ToggleState::* secondToggle = nullptr;
};

constexpr PriorityChoice kPriorities[] = {
    {L"破裂 / 沉沦保层", {L"接招优先", L"保层优先"}, &ToggleState::protectCountsFirst},
    {L"食指李箱", {L"指令优先", L"解放优先"}, &ToggleState::indexYiGuardFirst},
    {L"食指堂吉诃德", {L"指令优先", L"解放优先"}, &ToggleState::indexDonGuardFirst},
    {L"定事务所 E.G.O（可多选）", {L"光斩优先", L"缺色补札"},
     &ToggleState::dingEgoFinisher, &ToggleState::dingEgoRefill},
    {L"回合自动按 P", {L"手动按 P", L"自动按 P"}, &ToggleState::autoPressP},
};

const wchar_t* GroupLabelWide(RuleGroup g) {
    switch (g) {
        case RuleGroup::Core:     return L"核心";
        case RuleGroup::General:  return L"通用";
        case RuleGroup::Team:     return L"体系";
        case RuleGroup::Identity: return L"人格";
        default:                  return L"其他";
    }
}

bool EndsWithCaseInsensitive(const wchar_t* path, const wchar_t* suffix) {
    if (path == nullptr || suffix == nullptr) return false;
    const size_t pLen = std::wcslen(path);
    const size_t sLen = std::wcslen(suffix);
    if (pLen < sLen) return false;
    for (size_t i = 0; i < sLen; ++i) {
        if (std::towlower(path[pLen - sLen + i]) != std::towlower(suffix[i])) {
            return false;
        }
    }
    return true;
}

class ScopedComInit {
public:
    ScopedComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        shouldUninit_ = (hr == S_OK || hr == S_FALSE);
        ok_ = SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE;
    }
    ~ScopedComInit() {
        if (shouldUninit_) {
            CoUninitialize();
        }
    }
    bool Ok() const { return ok_; }

private:
    bool shouldUninit_ = false;
    bool ok_ = false;
};

// Offscreen 32-bit premultiplied BGRA DIBSection backed by a memory DC.
struct LayeredSurface {
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    HBITMAP oldBmp = nullptr;
    void* bits = nullptr;
    int width = 0;
    int height = 0;

    ~LayeredSurface() { Destroy(); }

    void Destroy() {
        if (memDc != nullptr) {
            if (oldBmp != nullptr) {
                SelectObject(memDc, oldBmp);
                oldBmp = nullptr;
            }
            if (dib != nullptr) {
                DeleteObject(dib);
                dib = nullptr;
            }
            DeleteDC(memDc);
            memDc = nullptr;
        }
        bits = nullptr;
        width = 0;
        height = 0;
    }

    bool EnsureSize(int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (memDc != nullptr && dib != nullptr && width == w && height == h) {
            return true;
        }
        Destroy();

        HDC screenDc = GetDC(nullptr);
        memDc = CreateCompatibleDC(screenDc);
        if (screenDc != nullptr) {
            ReleaseDC(nullptr, screenDc);
        }
        if (memDc == nullptr) {
            return false;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;  // top-down DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib == nullptr || bits == nullptr) {
            Destroy();
            return false;
        }
        oldBmp = static_cast<HBITMAP>(SelectObject(memDc, dib));
        width = w;
        height = h;
        return true;
    }
};

// Encodes premultiplied top-down 32-bit BGRA buffer to straight-alpha PNG via WIC.
bool SavePremultipliedBgraToPng(const uint8_t* pbgra, int width, int height, const wchar_t* outPath) {
    if (pbgra == nullptr || width <= 0 || height <= 0 || outPath == nullptr || outPath[0] == L'\0') {
        return false;
    }

    ScopedComInit com;
    if (!com.Ok()) {
        return false;
    }

    // Un-premultiply into straight BGRA so PNG viewers display exact alpha without darkening.
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> straight(pixelCount * 4u, 0);
    for (size_t i = 0; i < pixelCount; ++i) {
        const uint8_t b = pbgra[i * 4u + 0u];
        const uint8_t g = pbgra[i * 4u + 1u];
        const uint8_t r = pbgra[i * 4u + 2u];
        const uint8_t a = pbgra[i * 4u + 3u];
        if (a == 0) {
            continue;
        }
        if (a == 255) {
            straight[i * 4u + 0u] = b;
            straight[i * 4u + 1u] = g;
            straight[i * 4u + 2u] = r;
            straight[i * 4u + 3u] = 255;
        } else {
            auto unpremul = [a](uint8_t c) -> uint8_t {
                const uint32_t v = (static_cast<uint32_t>(c) * 255u + static_cast<uint32_t>(a) / 2u) /
                                   static_cast<uint32_t>(a);
                return static_cast<uint8_t>(v > 255u ? 255u : v);
            };
            straight[i * 4u + 0u] = unpremul(b);
            straight[i * 4u + 1u] = unpremul(g);
            straight[i * 4u + 2u] = unpremul(r);
            straight[i * 4u + 3u] = a;
        }
    }

    IWICImagingFactory* wic = nullptr;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (FAILED(hr) || wic == nullptr) {
        return false;
    }

    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;

    bool ok = false;
    do {
        hr = wic->CreateStream(&stream);
        if (FAILED(hr) || stream == nullptr) break;
        hr = stream->InitializeFromFilename(outPath, GENERIC_WRITE);
        if (FAILED(hr)) break;

        hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
        if (FAILED(hr) || encoder == nullptr) break;
        hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
        if (FAILED(hr)) break;

        hr = encoder->CreateNewFrame(&frame, &props);
        if (FAILED(hr) || frame == nullptr) break;
        hr = frame->Initialize(props);
        if (FAILED(hr)) break;

        hr = frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height));
        if (FAILED(hr)) break;

        WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
        hr = frame->SetPixelFormat(&pixelFormat);
        if (FAILED(hr)) break;

        const UINT stride = static_cast<UINT>(width) * 4u;
        const UINT bufSize = stride * static_cast<UINT>(height);
        hr = frame->WritePixels(static_cast<UINT>(height), stride, bufSize, straight.data());
        if (FAILED(hr)) break;

        hr = frame->Commit();
        if (FAILED(hr)) break;

        hr = encoder->Commit();
        if (FAILED(hr)) break;

        ok = true;
    } while (false);

    SafeRelease(props);
    SafeRelease(frame);
    SafeRelease(encoder);
    SafeRelease(stream);
    SafeRelease(wic);
    return ok;
}

bool SavePremultipliedBgraToBmp(const uint8_t* pbgra, int width, int height, const wchar_t* outPath) {
    if (pbgra == nullptr || width <= 0 || height <= 0 || outPath == nullptr || outPath[0] == L'\0') {
        return false;
    }
    const uint32_t imageBytes = static_cast<uint32_t>(width) * static_cast<uint32_t>(height) * 4u;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;  // 'BM'
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + imageBytes;

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = width;
    bih.biHeight = -height;  // top-down
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = imageBytes;

    std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    ofs.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    ofs.write(reinterpret_cast<const char*>(pbgra), static_cast<std::streamsize>(imageBytes));
    return ofs.good();
}

struct CachedRuleStrings {
    std::wstring name;
    std::wstring summary;
    std::wstring requirement;
};

struct RowLayoutItem {
    size_t ruleIndex = 0;
    D2D1_RECT_F contentRect{};  // relative to scroll content origin (x in card coords, y from 0)
};

struct OperationStatus {
    const wchar_t* label;
    D2D1_COLOR_F color;
};

// Self-contained Direct2D renderer & interactive state for the SmartP v2 overlay.
class OverlayCanvas {
public:
    OverlayCanvas() = default;
    ~OverlayCanvas() { ReleaseResources(); }

    bool InitGraphics() {
        if (d2dFactory_ != nullptr && dwFactory_ != nullptr && dcTarget_ != nullptr && brush_ != nullptr) {
            return true;
        }
        ReleaseResources();

        HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_);
        if (FAILED(hr) || d2dFactory_ == nullptr) {
            return false;
        }

        hr = DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(&dwFactory_));
        if (FAILED(hr) || dwFactory_ == nullptr) {
            ReleaseResources();
            return false;
        }

        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f,
            D2D1_RENDER_TARGET_USAGE_NONE,
            D2D1_FEATURE_LEVEL_DEFAULT);

        hr = d2dFactory_->CreateDCRenderTarget(&props, &dcTarget_);
        if (FAILED(hr) || dcTarget_ == nullptr) {
            ReleaseResources();
            return false;
        }

        // Critical: GRAYSCALE antialiasing preserves exact per-pixel alpha on transparent layered DCs.
        dcTarget_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dcTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

        hr = dcTarget_->CreateSolidColorBrush(Palette::kTextPrimary, &brush_);
        if (FAILED(hr) || brush_ == nullptr) {
            ReleaseResources();
            return false;
        }

        const D2D1_GRADIENT_STOP headerStops[] = {
            {0.0f, Palette::kHeaderEdge},
            {0.24f, Palette::kHeader},
            {1.0f, Palette::kHeaderInset},
        };
        ID2D1GradientStopCollection* stops = nullptr;
        if (SUCCEEDED(dcTarget_->CreateGradientStopCollection(headerStops, 3, &stops))) {
            dcTarget_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(), D2D1::Point2F(0.0f, 1.0f)),
                stops, &headerBrush_);
            stops->Release();
        }

        if (!typo_.Create(dwFactory_)) {
            ReleaseResources();
            return false;
        }

        return true;
    }

    void ReleaseResources() {
        typo_.Release();
        SafeRelease(headerBrush_);
        SafeRelease(brush_);
        SafeRelease(dcTarget_);
        SafeRelease(dwFactory_);
        SafeRelease(d2dFactory_);
        surface_.Destroy();
    }

    void BindBus(ToggleBus* bus) {
        bus_ = bus;
        lastGeneration_ = 0;
        SyncFromBus(true);
    }

    void SetDpiScale(float scale) {
        dpiScale_ = std::clamp(scale, 0.75f, 5.0f);
    }

    float DpiScale() const { return dpiScale_; }

    void SetExpandedHeight(float h) {
        expandedHeight_ = std::clamp(h, Metrics::kMinExpandedHeight, Metrics::kExpandedHeight);
    }

    void SetCollapsed(bool collapsed, bool instant = false) {
        collapsed_ = collapsed;
        if (instant) {
            collapseT_ = collapsed ? 1.0f : 0.0f;
        }
    }

    bool IsCollapsed() const { return collapsed_; }

    // Synchronizes toggle state, metas, and stats from ToggleBus if generation changed.
    // Returns true if visual state changed and a redraw/animation is needed.
    bool SyncFromBus(bool snapAnimations = false) {
        if (bus_ == nullptr) {
            return false;
        }
        const uint64_t gen = bus_->Generation();
        if (!snapAnimations && gen == lastGeneration_ && !metas_.empty()) {
            return false;
        }
        lastGeneration_ = gen;

        const auto newMetas = bus_->CopyRuleMetas();
        const bool metasChanged = (newMetas.size() != metas_.size());
        metas_ = newMetas;
        state_ = bus_->GetSnapshot();
        stats_ = bus_->GetStats();

        const size_t n = std::min(metas_.size(), kMaxRules);
        if (metasChanged || cachedStrings_.size() != n) {
            cachedStrings_.resize(n);
            for (size_t i = 0; i < n; ++i) {
                cachedStrings_[i].name = Utf8ToWide(metas_[i].displayNameUtf8);
                cachedStrings_[i].summary = Utf8ToWide(metas_[i].summaryUtf8);
                const auto dependency = Utf8ToWide(metas_[i].dependencyUtf8);
                cachedStrings_[i].requirement = dependency;
                if (dependency == L"敌方意图与集中战") {
                    cachedStrings_[i].requirement = L"需集中战及敌方意图";
                } else if (dependency == L"需要状态数据") {
                    cachedStrings_[i].requirement = L"需战斗状态数据";
                }
            }
        }

        if (snapAnimations) {
            masterAnimT_ = state_.masterEnabled ? 1.0f : 0.0f;
            for (size_t i = 0; i < kMaxRules; ++i) {
                ruleAnimT_[i] = (i < n && state_.enabled[i]) ? 1.0f : 0.0f;
                ruleHoverT_[i] = 0.0f;
            }
            collapseT_ = collapsed_ ? 1.0f : 0.0f;
            scrollOffset_ = targetScrollOffset_;
        }

        RebuildListLayout();
        return true;
    }

    // Advances all smooth animations by dt seconds. Returns true if still animating.
    bool StepAnimations(float dt) {
        const float clampedDt = std::clamp(dt, 0.001f, 0.05f);
        bool active = false;

        auto step = [&](float& cur, float target, float speed) {
            const float next = ApproachExp(cur, target, clampedDt, speed);
            if (next != target) {
                active = true;
            }
            if (next != cur) {
                cur = next;
            }
        };

        step(collapseT_, collapsed_ ? 1.0f : 0.0f, 16.0f);
        step(masterAnimT_, state_.masterEnabled ? 1.0f : 0.0f, 18.0f);
        step(masterHoverT_, (hoveredTarget_ == HoverTarget::MasterCard) ? 1.0f : 0.0f, 18.0f);
        step(disableAllHoverT_, (hoveredTarget_ == HoverTarget::DisableAllBtn) ? 1.0f : 0.0f, 18.0f);
        step(chevronHoverT_, (hoveredTarget_ == HoverTarget::ChevronBtn) ? 1.0f : 0.0f, 18.0f);
        step(scrollHoverT_, (hoveredTarget_ == HoverTarget::Scrollbar || draggingScroll_) ? 1.0f : 0.0f, 16.0f);

        const size_t n = std::min(metas_.size(), kMaxRules);
        for (size_t i = 0; i < n; ++i) {
            step(ruleAnimT_[i], state_.enabled[i] ? 1.0f : 0.0f, 18.0f);
            const float hovTarget = (hoveredTarget_ == HoverTarget::RuleRow && hoveredItem_ == static_cast<int>(i))
                                        ? 1.0f
                                        : 0.0f;
            step(ruleHoverT_[i], hovTarget, 18.0f);
        }

        const float maxScroll = MaxScrollOffset();
        targetScrollOffset_ = std::clamp(targetScrollOffset_, 0.0f, maxScroll);
        const float nextScroll = ApproachExp(scrollOffset_, targetScrollOffset_, clampedDt, 20.0f);
        if (std::fabs(nextScroll - targetScrollOffset_) > 0.25f) {
            scrollOffset_ = nextScroll;
            active = true;
        } else {
            scrollOffset_ = targetScrollOffset_;
        }

        return active;
    }

    // Computes current card and bitmap dimensions in DIPs and physical pixels.
    void ComputeDimensions(float& outPanelW, float& outPanelH, int& outPxW, int& outPxH) const {
        outPanelW = Metrics::kExpandedWidth + (Metrics::kCollapsedWidth - Metrics::kExpandedWidth) * collapseT_;
        const float chrome = Metrics::kHeaderHeight + 8.0f + Metrics::kMasterCardHeight +
                             9.0f + Metrics::kTabsHeight + 9.0f + Metrics::kFooterHeight + 4.0f;
        const float pageHeight = std::min(expandedHeight_, chrome + totalContentHeight_);
        outPanelH = pageHeight + (Metrics::kCollapsedHeight - pageHeight) * collapseT_;
        const float surfW = outPanelW + Metrics::kShadowPad * 2.0f;
        const float surfH = outPanelH + Metrics::kShadowPad * 2.0f;
        outPxW = std::max(1, static_cast<int>(std::lround(surfW * dpiScale_)));
        outPxH = std::max(1, static_cast<int>(std::lround(surfH * dpiScale_)));
    }

    bool RenderToSurface() {
        if (!InitGraphics()) {
            return false;
        }

        float panelW = 0.0f;
        float panelH = 0.0f;
        int pxW = 0;
        int pxH = 0;
        ComputeDimensions(panelW, panelH, pxW, pxH);

        if (!surface_.EnsureSize(pxW, pxH)) {
            return false;
        }

        RECT bindRc{0, 0, pxW, pxH};
        if (FAILED(dcTarget_->BindDC(surface_.memDc, &bindRc))) {
            return false;
        }

        dcTarget_->SetDpi(96.0f * dpiScale_, 96.0f * dpiScale_);
        dcTarget_->BeginDraw();
        dcTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
        dcTarget_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

        const D2D1_RECT_F card = D2D1::RectF(
            Metrics::kShadowPad,
            Metrics::kShadowPad,
            Metrics::kShadowPad + panelW,
            Metrics::kShadowPad + panelH);
        cardRect_ = card;

        const size_t enabledCount = CountEnabledRules();
        const size_t unavailableCount = CountUnavailableRules();
        const OperationStatus status = GetOperationStatus(enabledCount, unavailableCount);

        DrawDropShadow(dcTarget_, card, Metrics::kPanelRadius, brush_);
        DrawCutPlate(dcTarget_, d2dFactory_, card, 9.0f, Palette::kPanel, Palette::kPanelBorder, brush_);

        // Switch header layouts as the window folds.
        if (collapseT_ < 0.55f) {
            DrawExpandedHeader(card);
        } else {
            DrawCompactHeader(card, status);
        }

        // Body (Master Toggle + Scrollable Rule List + Footer) smoothly fades out as panel collapses.
        const float bodyOpacity = std::clamp(1.0f - collapseT_ * 2.4f, 0.0f, 1.0f);
        if (bodyOpacity > 0.02f && panelH > Metrics::kHeaderHeight + 40.0f) {
            ID2D1RoundedRectangleGeometry* clipGeom = nullptr;
            ID2D1Layer* bodyLayer = nullptr;
            const D2D1_ROUNDED_RECT panelRounded =
                D2D1::RoundedRect(card, Metrics::kPanelRadius, Metrics::kPanelRadius);
            bool pushedLayer = false;
            if (SUCCEEDED(d2dFactory_->CreateRoundedRectangleGeometry(panelRounded, &clipGeom)) &&
                clipGeom != nullptr &&
                SUCCEEDED(dcTarget_->CreateLayer(nullptr, &bodyLayer)) &&
                bodyLayer != nullptr) {
                D2D1_LAYER_PARAMETERS lp = D2D1::LayerParameters(
                    card,
                    clipGeom,
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                    D2D1::IdentityMatrix(),
                    bodyOpacity);
                dcTarget_->PushLayer(lp, bodyLayer);
                pushedLayer = true;
            }

            DrawMasterSection(card, enabledCount, unavailableCount);
            DrawGroupTabs(card);
            DrawRuleListSection(card);
            DrawFooterSection(card, status);

            if (pushedLayer) {
                dcTarget_->PopLayer();
            }
            SafeRelease(bodyLayer);
            SafeRelease(clipGeom);
        } else {
            masterRect_ = {};
            tabRects_.fill({});
            listViewport_ = {};
            scrollbarTrackRect_ = {};
            footerRect_ = {};
        }

        const HRESULT endHr = dcTarget_->EndDraw();
        if (endHr == D2DERR_RECREATE_TARGET) {
            ReleaseResources();
            return false;
        }
        return SUCCEEDED(endHr);
    }

    const LayeredSurface& Surface() const { return surface_; }

    // Interaction helpers (all coordinates in DIPs relative to window client origin).
    enum class HoverTarget {
        None,
        HeaderDrag,
        DisableAllBtn,
        ExitBtn,
        ChevronBtn,
        MasterCard,
        GroupTab,
        RuleRow,
        PriorityOption,
        Scrollbar,
    };

    bool ExitRequested() const { return exitRequested_; }

    bool IsInsideCard(float dipX, float dipY) const {
        return PointInRect(dipX, dipY, cardRect_);
    }

    // Returns true if hover state changed (needs anim timer).
    bool OnMouseMove(float dipX, float dipY) {
        if (draggingScroll_) {
            UpdateScrollFromThumbDrag(dipY);
            return true;
        }

        HoverTarget nextTarget = HoverTarget::None;
        int nextItem = -1;

        if (PointInRect(dipX, dipY, exitRect_)) {
            nextTarget = HoverTarget::ExitBtn;
        } else if (PointInRect(dipX, dipY, chevronBtnRect_)) {
            nextTarget = HoverTarget::ChevronBtn;
        } else if (PointInRect(dipX, dipY, disableAllBtnRect_)) {
            nextTarget = HoverTarget::DisableAllBtn;
        } else if (PointInRect(dipX, dipY, headerRect_)) {
            nextTarget = HoverTarget::HeaderDrag;
        } else if (collapseT_ < 0.25f) {
            const auto hitTab = std::find_if(tabRects_.begin(), tabRects_.end(), [&](const D2D1_RECT_F& r) {
                return r.right > r.left && PointInRect(dipX, dipY, r);
            });
            if (hitTab != tabRects_.end()) {
                nextTarget = HoverTarget::GroupTab;
                nextItem = static_cast<int>(hitTab - tabRects_.begin());
            } else if (PointInRect(dipX, dipY, masterRect_)) {
                nextTarget = HoverTarget::MasterCard;
            } else if (PointInRect(dipX, dipY, ExpandedHitRect(scrollbarTrackRect_, 5.0f)) &&
                       MaxScrollOffset() > 1.0f) {
                nextTarget = HoverTarget::Scrollbar;
            } else if (PointInRect(dipX, dipY, listViewport_)) {
                const float contentY = (dipY - listViewport_.top) + scrollOffset_;
                for (const auto& row : rowItems_) {
                    if (!PointInRect(dipX, contentY, row.contentRect)) {
                        continue;
                    }
                    if (activeTab_ == kPriorityTab) {
                        for (int choice = 0; choice < 2; ++choice) {
                            if (PointInRect(dipX, contentY, PriorityOptionRect(row.contentRect, choice))) {
                                nextTarget = HoverTarget::PriorityOption;
                                nextItem = static_cast<int>(row.ruleIndex) * 2 + choice;
                            }
                        }
                    } else {
                        nextTarget = HoverTarget::RuleRow;
                        nextItem = static_cast<int>(row.ruleIndex);
                    }
                    break;
                }
            }
        }

        const bool changed = (nextTarget != hoveredTarget_ || nextItem != hoveredItem_);
        hoveredTarget_ = nextTarget;
        hoveredItem_ = nextItem;
        return changed;
    }

    bool OnMouseLeave() {
        if (hoveredTarget_ == HoverTarget::None && hoveredItem_ == -1) {
            return false;
        }
        hoveredTarget_ = HoverTarget::None;
        hoveredItem_ = -1;
        return true;
    }

    enum class PressAction {
        None,
        StartWindowDrag,
        HandledControl,
    };

    PressAction OnMouseDown(float dipX, float dipY) {
        OnMouseMove(dipX, dipY);

        if (hoveredTarget_ == HoverTarget::Scrollbar && MaxScrollOffset() > 1.0f) {
            const auto thumb = CurrentScrollbarThumb();
            const float thumbHeight = thumb.bottom - thumb.top;
            scrollGrabOffset_ = dipY >= thumb.top && dipY < thumb.bottom
                ? dipY - thumb.top : thumbHeight * 0.5f;
            draggingScroll_ = true;
            UpdateScrollFromThumbDrag(dipY);
            return PressAction::HandledControl;
        }

        if (hoveredTarget_ == HoverTarget::HeaderDrag) {
            return PressAction::StartWindowDrag;
        }

        if (hoveredTarget_ == HoverTarget::ChevronBtn ||
            hoveredTarget_ == HoverTarget::ExitBtn ||
            hoveredTarget_ == HoverTarget::DisableAllBtn ||
            hoveredTarget_ == HoverTarget::MasterCard ||
            hoveredTarget_ == HoverTarget::GroupTab ||
            hoveredTarget_ == HoverTarget::PriorityOption ||
            hoveredTarget_ == HoverTarget::RuleRow) {
            pressedTarget_ = hoveredTarget_;
            pressedItem_ = hoveredItem_;
            return PressAction::HandledControl;
        }

        return PressAction::None;
    }

    // Returns true if state changed and redraw/animation is required.
    bool OnMouseUp(float dipX, float dipY) {
        if (draggingScroll_) {
            draggingScroll_ = false;
            OnMouseMove(dipX, dipY);
            return true;
        }

        OnMouseMove(dipX, dipY);
        const HoverTarget pt = pressedTarget_;
        const int pr = pressedItem_;
        pressedTarget_ = HoverTarget::None;
        pressedItem_ = -1;

        if (pt == HoverTarget::None) {
            return false;
        }

        if (pt == hoveredTarget_ && pr == hoveredItem_) {
            switch (pt) {
                case HoverTarget::ChevronBtn:
                    SetCollapsed(!collapsed_, false);
                    return true;

                case HoverTarget::ExitBtn:
                    exitRequested_ = true;
                    return true;

                case HoverTarget::DisableAllBtn:
                    if (bus_ != nullptr) {
                        bus_->DisableAll();
                        SyncFromBus(false);
                    }
                    return true;

                case HoverTarget::MasterCard:
                    if (bus_ != nullptr) {
                        bus_->SetMaster(!state_.masterEnabled);
                        SyncFromBus(false);
                    }
                    return true;

                case HoverTarget::GroupTab:
                    if (pr >= 0 && static_cast<size_t>(pr) < kMenuTabCount &&
                        activeTab_ != static_cast<size_t>(pr)) {
                        activeTab_ = static_cast<size_t>(pr);
                        scrollOffset_ = targetScrollOffset_ = 0.0f;
                        RebuildListLayout();
                    }
                    return true;

                case HoverTarget::PriorityOption:
                    if (bus_ != nullptr && pr >= 0 && static_cast<size_t>(pr / 2) < std::size(kPriorities)) {
                        const auto& priority = kPriorities[pr / 2];
                        const bool right = pr % 2 != 0;
                        if (priority.secondToggle != nullptr) {
                            const auto field = right ? priority.secondToggle : priority.field;
                            bus_->SetPriority(field, !(state_.*field));
                        } else {
                            bus_->SetPriority(priority.field, right);
                        }
                        SyncFromBus(false);
                    }
                    return true;

                case HoverTarget::RuleRow:
                    if (bus_ != nullptr && pr >= 0 && static_cast<size_t>(pr) < state_.ruleCount) {
                        const size_t idx = static_cast<size_t>(pr);
                        bus_->SetRuleEnabled(idx, !state_.enabled[idx]);
                        SyncFromBus(false);
                    }
                    return true;

                default:
                    break;
            }
        }
        return true;
    }

    bool OnMouseWheel(int wheelDelta) {
        if (collapseT_ > 0.2f || MaxScrollOffset() <= 0.5f) {
            return false;
        }
        const float steps = static_cast<float>(wheelDelta) / static_cast<float>(WHEEL_DELTA);
        targetScrollOffset_ = std::clamp(targetScrollOffset_ - steps * 58.0f, 0.0f, MaxScrollOffset());
        return true;
    }

    bool IsDraggingScrollbar() const { return draggingScroll_; }

    void CancelPointerPress() {
        draggingScroll_ = false;
        pressedTarget_ = HoverTarget::None;
        pressedItem_ = -1;
    }

private:
    static D2D1_RECT_F ExpandedHitRect(const D2D1_RECT_F& r, float pad) {
        return D2D1::RectF(r.left - pad, r.top - pad, r.right + pad, r.bottom + pad);
    }

    size_t CountEnabledRules() const {
        const size_t n = std::min(state_.ruleCount, kMaxRules);
        size_t cnt = 0;
        for (size_t i = 0; i < n; ++i) {
            if (state_.enabled[i]) ++cnt;
        }
        return cnt;
    }

    size_t CountUnavailableRules() const {
        if (!state_.masterEnabled) {
            return 0;
        }
        const size_t n = std::min(state_.ruleCount, kMaxRules);
        size_t cnt = 0;
        for (size_t i = 0; i < n; ++i) {
            if (state_.enabled[i] && state_.degraded[i]) ++cnt;
        }
        return cnt;
    }

    OperationStatus GetOperationStatus(size_t enabled, size_t unavailable) const {
        if (!state_.masterEnabled || !state_.AnyRuleOrCoreEnabled()) {
            return {L"原版模式", Palette::kTextSecondary};
        }
        if (!stats_.selfCheckOk || !stats_.hooksInstalled || enabled == unavailable) {
            return {L"不可用", Palette::kAmberText};
        }
        if (stats_.inBattle) {
            return {L"战斗中", Palette::kBrass};
        }
        return {L"待命", Palette::kTextPrimary};
    }

    float MaxScrollOffset() const {
        const float viewH = std::max(0.0f, listViewport_.bottom - listViewport_.top);
        return std::max(0.0f, totalContentHeight_ - viewH);
    }

    D2D1_RECT_F CurrentScrollbarThumb() const {
        return ScrollThumbRect(scrollbarTrackRect_, totalContentHeight_,
                               listViewport_.bottom - listViewport_.top, scrollOffset_);
    }

    void UpdateScrollFromThumbDrag(float dipY) {
        const auto thumb = CurrentScrollbarThumb();
        const float travel = scrollbarTrackRect_.bottom - scrollbarTrackRect_.top - (thumb.bottom - thumb.top);
        if (travel <= 0.0f) {
            return;
        }
        const float frac = std::clamp((dipY - scrollbarTrackRect_.top - scrollGrabOffset_) / travel, 0.0f, 1.0f);
        targetScrollOffset_ = frac * MaxScrollOffset();
        scrollOffset_ = targetScrollOffset_;
    }

    static D2D1_RECT_F PriorityOptionRect(const D2D1_RECT_F& row, int choice) {
        const float middle = (row.left + row.right) * 0.5f;
        return D2D1::RectF(choice == 0 ? row.left + 10.0f : middle + 3.0f,
                          row.top + 32.0f,
                          choice == 0 ? middle - 3.0f : row.right - 10.0f,
                          row.bottom - 9.0f);
    }

    void RebuildListLayout() {
        rowItems_.clear();
        const float left = Metrics::kShadowPad + Metrics::kPadX;
        const float right = Metrics::kShadowPad + Metrics::kExpandedWidth - Metrics::kPadX - Metrics::kScrollbarGutter;
        float y = 2.0f;
        if (activeTab_ == kPriorityTab) {
            for (size_t i = 0; i < std::size(kPriorities); ++i) {
                rowItems_.push_back({i, D2D1::RectF(left, y, right, y + kPriorityRowHeight)});
                y += kPriorityRowHeight + Metrics::kRowGap;
            }
            totalContentHeight_ = y + 5.0f;
            return;
        }
        for (size_t i = 0; i < std::min(metas_.size(), kMaxRules); ++i) {
            const auto group = std::find(kMenuGroups.begin(), kMenuGroups.end(), metas_[i].group);
            if (group == kMenuGroups.end()) continue;
            const auto tab = 1 + static_cast<size_t>(group - kMenuGroups.begin());
            if (tab != activeTab_) continue;
            const bool unavailable = state_.masterEnabled && state_.enabled[i] && state_.degraded[i];
            const float h = unavailable && !cachedStrings_[i].requirement.empty()
                ? Metrics::kRowHeightWithRequirement : Metrics::kRowHeightNormal;
            rowItems_.push_back({i, D2D1::RectF(left, y, right, y+h)});
            y += h + Metrics::kRowGap;
        }
        totalContentHeight_ = rowItems_.empty() ? Metrics::kRowHeightNormal : y + 5.0f;
    }

    void DrawHeaderPlate() {
        const auto& rect = headerRect_;
        if (headerBrush_ != nullptr) {
            headerBrush_->SetStartPoint(D2D1::Point2F(rect.left, rect.top));
            headerBrush_->SetEndPoint(D2D1::Point2F(rect.left, rect.bottom));
        }
        DrawCutPlate(dcTarget_, d2dFactory_, rect, 7.0f, Palette::kHeader,
                     Palette::kDivider, brush_, headerBrush_);

        const float x = rect.right - 58.0f;
        const float y = rect.top + 4.0f;
        brush_->SetColor(WithAlpha(Palette::kBrass, 0.66f));
        dcTarget_->DrawLine({x, y + 3.0f}, {x + 5.0f, y}, brush_, 1.0f);
        dcTarget_->DrawLine({x + 5.0f, y}, {x + 24.0f, y}, brush_, 1.0f);
        for (float tick = x + 28.0f; tick < x + 45.0f; tick += 5.0f) {
            dcTarget_->DrawLine({tick, y + 3.0f}, {tick + 2.0f, y}, brush_, 1.0f);
        }
    }

    void DrawExpandedHeader(const D2D1_RECT_F& card) {
        const float height = Metrics::kHeaderHeight +
            (Metrics::kCollapsedHeight - Metrics::kHeaderHeight) * std::min(collapseT_ / 0.55f, 1.0f);
        headerRect_ = D2D1::RectF(card.left + 3.0f, card.top + 3.0f, card.right - 3.0f, card.top + height - 3.0f);
        DrawHeaderPlate();
        const float cy = (headerRect_.top + headerRect_.bottom) * 0.5f;
        const float markRadius = std::min(18.0f, (height - 8.0f) * 0.5f);
        DrawCommandMark(dcTarget_, D2D1::RectF(card.left + 34.0f - markRadius, cy - markRadius,
                                               card.left + 34.0f + markRadius, cy + markRadius), brush_);
        const float titleLeft = card.left + 65.0f;
        const float titleOpacity = std::clamp(1.0f - collapseT_ * 2.4f, 0.0f, 1.0f);
        brush_->SetColor(WithAlpha(Palette::kBrass, titleOpacity));
        DrawTextRect(dcTarget_, dwFactory_, typo_.brandCompact, L"玻璃窗",
                     D2D1::RectF(titleLeft, cy - 26.0f, card.right - 155.0f, cy - 7.0f), brush_);
        brush_->SetColor(WithAlpha(Palette::kTextPrimary, titleOpacity));
        DrawTextRect(dcTarget_, dwFactory_, typo_.brand, L"作战指令",
                     D2D1::RectF(titleLeft, cy - 12.0f, card.right - 155.0f, cy + 24.0f), brush_);

        const float btnH = 26.0f;
        const float btnTop = cy - btnH * 0.5f;
        chevronBtnRect_ = D2D1::RectF(card.right - 12.0f - 28.0f, btnTop, card.right - 12.0f, btnTop + btnH);
        exitRect_ = D2D1::RectF(chevronBtnRect_.left-47, btnTop, chevronBtnRect_.left-5, btnTop+btnH);
        disableAllBtnRect_ = D2D1::RectF(exitRect_.left-65, btnTop, exitRect_.left-5, btnTop+btnH);
        DrawPillButton(dcTarget_, dwFactory_, typo_.button, exitRect_, L"退出",
                       hoveredTarget_ == HoverTarget::ExitBtn ? 1.0f : 0.0f,
                       pressedTarget_ == HoverTarget::ExitBtn, true, brush_);

        DrawPillButton(
            dcTarget_,
            dwFactory_,
            typo_.button,
            disableAllBtnRect_,
            L"全部关闭",
            disableAllHoverT_,
            pressedTarget_ == HoverTarget::DisableAllBtn,
            true,
            brush_);

        DrawChevronButton(
            dcTarget_,
            chevronBtnRect_,
            collapseT_,
            chevronHoverT_,
            pressedTarget_ == HoverTarget::ChevronBtn,
            brush_);

        // Subtle header bottom hairline.
        brush_->SetColor(Palette::kDivider);
        dcTarget_->DrawLine(
            D2D1::Point2F(card.left + 12.0f, headerRect_.bottom),
            D2D1::Point2F(card.right - 12.0f, headerRect_.bottom),
            brush_,
            1.0f);
    }

    void DrawCompactHeader(const D2D1_RECT_F& card, const OperationStatus& status) {
        headerRect_ = D2D1::RectF(card.left + 3.0f, card.top + 3.0f, card.right - 3.0f,
                                  card.top + Metrics::kCollapsedHeight - 3.0f);
        disableAllBtnRect_ = {};
        exitRect_ = {};
        const float cy = card.top + Metrics::kCollapsedHeight * 0.5f;

        DrawHeaderPlate();
        DrawCommandMark(dcTarget_, D2D1::RectF(card.left + 11.0f, cy - 10.0f,
                                               card.left + 31.0f, cy + 10.0f), brush_);
        const auto brandRect = D2D1::RectF(card.left+38,cy-12,card.left+117,cy+12);
        brush_->SetColor(Palette::kTextPrimary);
        DrawTextRect(dcTarget_, dwFactory_, typo_.brandCompact, L"玻璃窗", brandRect, brush_);

        // Expand chevron button on right.
        chevronBtnRect_ = D2D1::RectF(card.right - 10.0f - 26.0f, cy - 13.0f, card.right - 10.0f, cy + 13.0f);
        DrawChevronButton(
            dcTarget_,
            chevronBtnRect_,
            collapseT_,
            chevronHoverT_,
            pressedTarget_ == HoverTarget::ChevronBtn,
            brush_);

        const auto statusRect = D2D1::RectF(
            card.left + 118.0f, cy - 10.0f, chevronBtnRect_.left - 6.0f, cy + 10.0f);
        DrawStatusPlate(statusRect, status);
    }

    void DrawStatusPlate(const D2D1_RECT_F& rect, const OperationStatus& status) {
        brush_->SetColor(Palette::kPanel);
        dcTarget_->FillRectangle(rect, brush_);
        brush_->SetColor(Palette::kDivider);
        dcTarget_->DrawRectangle(rect, brush_, 0.8f);
        brush_->SetColor(status.color);
        dcTarget_->FillRectangle(D2D1::RectF(rect.left, rect.top + 2, rect.left + 2, rect.bottom - 2), brush_);
        DrawTextRect(dcTarget_, dwFactory_, typo_.badge, status.label, rect, brush_);
    }

    void DrawMasterSection(const D2D1_RECT_F& card, size_t enabledCount, size_t unavailableCount) {
        const float top = card.top + Metrics::kHeaderHeight + 8.0f;
        masterRect_ = D2D1::RectF(
            card.left + Metrics::kPadX,
            top,
            card.right - Metrics::kPadX,
            top + Metrics::kMasterCardHeight);

        const auto fill = pressedTarget_ == HoverTarget::MasterCard ? Palette::kCardPress
            : LerpColor(Palette::kCardBg, Palette::kCardHover, masterHoverT_);
        DrawCutPlate(dcTarget_, d2dFactory_, masterRect_, 7.0f, fill, Palette::kPanelBorder, brush_);
        brush_->SetColor(LerpColor(Palette::kDivider, Palette::kBrass, masterAnimT_));
        dcTarget_->FillRectangle(D2D1::RectF(masterRect_.left + 1.0f, top + 11.0f,
                                              masterRect_.left + 3.0f, masterRect_.bottom - 11.0f), brush_);

        // The master checkbox stays at the right edge of the inset plate.
        const float toggleY = (masterRect_.top + masterRect_.bottom - Metrics::kMasterToggleH) * 0.5f;
        const D2D1_RECT_F toggleRect = D2D1::RectF(
            masterRect_.right - 18.0f - Metrics::kMasterToggleW,
            toggleY,
            masterRect_.right - 18.0f,
            toggleY + Metrics::kMasterToggleH);
        DrawMenuCheckbox(dcTarget_, toggleRect, masterAnimT_, false, Palette::kBrass, brush_);

        // Left text block.
        const float textLeft = masterRect_.left + 21.0f;
        const float textRight = toggleRect.left - 10.0f;
        const D2D1_RECT_F titleRect = D2D1::RectF(
            textLeft, top + 8.0f, textRight, top + 33.0f);
        brush_->SetColor(Palette::kTextPrimary);
        DrawTextRect(dcTarget_, dwFactory_, typo_.masterTitle, L"智能 P 键", titleRect, brush_);

        wchar_t subText[64]{};
        if (unavailableCount > 0) {
            std::swprintf(subText, 64, L"已选 %zu 项    暂不可用 %zu 项", enabledCount, unavailableCount);
        } else if (enabledCount > 0) {
            std::swprintf(subText, 64, L"已选 %zu 项", enabledCount);
        } else {
            std::swprintf(subText, 64, L"未选规则");
        }
        const D2D1_RECT_F subRect = D2D1::RectF(
            textLeft, top + 30.0f, textRight, top + 52.0f);
        brush_->SetColor(Palette::kTextSecondary);
        DrawTextRect(dcTarget_, dwFactory_, typo_.masterSub, subText, subRect, brush_);
    }

    void DrawGroupTabs(const D2D1_RECT_F& card) {
        const float left = card.left + Metrics::kPadX;
        const float top = masterRect_.bottom + 9.0f;
        const float width = (card.right - Metrics::kPadX - left) / kMenuTabCount;
        for (size_t i = 0; i < kMenuTabCount; ++i) {
            const float x = left + width * i;
            const auto cell = D2D1::RectF(x, top, x+width, top+Metrics::kTabsHeight);
            tabRects_[i] = cell;
            const auto face = D2D1::RectF(cell.left+3.5f, top+1, cell.right-3.5f, cell.bottom-1);
            const bool selected = activeTab_ == i;
            const bool hover = hoveredTarget_ == HoverTarget::GroupTab && hoveredItem_ == static_cast<int>(i);
            const bool pressed = pressedTarget_ == HoverTarget::GroupTab && pressedItem_ == static_cast<int>(i);
            const auto fill = selected ? HexRgb(0x54412Au)
                : pressed ? Palette::kCardPress : hover ? Palette::kCardHover : Palette::kCardBg;
            const auto border = selected ? Palette::kBrass : Palette::kDivider;
            DrawCutPlate(dcTarget_, d2dFactory_, face, 5.0f, fill, border, brush_);
            if (selected) {
                brush_->SetColor(Palette::kBrass);
                dcTarget_->FillRectangle(D2D1::RectF(face.left + 7.0f, face.bottom - 4.0f,
                                                      face.right - 7.0f, face.bottom - 1.0f), brush_);
            }
            brush_->SetColor(selected ? Palette::kTextPrimary : Palette::kTextSecondary);
            const wchar_t* label = i == kPriorityTab ? L"策略" : GroupLabelWide(kMenuGroups[i - 1]);
            DrawTextRect(dcTarget_, dwFactory_, typo_.button, label, cell, brush_);
        }
    }

    void DrawRuleListSection(const D2D1_RECT_F& card) {
        listViewport_ = D2D1::RectF(
            card.left,
            tabRects_.back().bottom + 9.0f,
            card.right,
            card.bottom - Metrics::kFooterHeight - 4.0f);

        if (listViewport_.bottom <= listViewport_.top + 10.0f) {
            scrollbarTrackRect_ = {};
            return;
        }

        const float maxScroll = MaxScrollOffset();
        scrollOffset_ = std::clamp(scrollOffset_, 0.0f, maxScroll);
        targetScrollOffset_ = std::clamp(targetScrollOffset_, 0.0f, maxScroll);

        dcTarget_->PushAxisAlignedClip(listViewport_, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const float viewTop = listViewport_.top;
        const float viewBottom = listViewport_.bottom;

        if (rowItems_.empty()) {
            brush_->SetColor(Palette::kTextSecondary);
            DrawTextRect(dcTarget_, dwFactory_, typo_.button, L"本组暂无规则", listViewport_, brush_);
        }
        // Draw rule rows.
        for (const auto& row : rowItems_) {
            const D2D1_RECT_F r = D2D1::RectF(
                row.contentRect.left,
                viewTop + row.contentRect.top - scrollOffset_,
                row.contentRect.right,
                viewTop + row.contentRect.bottom - scrollOffset_);
            if (r.bottom < viewTop - 6.0f || r.top > viewBottom + 6.0f) {
                continue;
            }
            if (activeTab_ == kPriorityTab) {
                DrawPriorityRow(row.ruleIndex, r);
            } else {
                DrawRuleRow(row.ruleIndex, r);
            }
        }

        // Soft bottom fade cue when more rules lie below the fold.
        if (maxScroll > 1.0f && scrollOffset_ < maxScroll - 2.0f) {
            const D2D1_RECT_F fadeRect = D2D1::RectF(
                card.left + 1.0f, viewBottom - 22.0f, card.right - 1.0f, viewBottom);
            D2D1_GRADIENT_STOP fStops[2] = {
                {0.0f, WithAlpha(Palette::kPanel, 0.0f)},
                {1.0f, WithAlpha(Palette::kPanel, 0.92f)},
            };
            ID2D1GradientStopCollection* fCol = nullptr;
            ID2D1LinearGradientBrush* fBrush = nullptr;
            if (SUCCEEDED(dcTarget_->CreateGradientStopCollection(fStops, 2, &fCol)) && fCol != nullptr) {
                dcTarget_->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(fadeRect.left, fadeRect.top),
                        D2D1::Point2F(fadeRect.left, fadeRect.bottom)),
                    fCol,
                    &fBrush);
                fCol->Release();
            }
            if (fBrush != nullptr) {
                dcTarget_->FillRectangle(fadeRect, fBrush);
                fBrush->Release();
            }
        }

        dcTarget_->PopAxisAlignedClip();

        // Thin custom scrollbar on the right gutter.
        scrollbarTrackRect_ = D2D1::RectF(
            card.right - 10.5f,
            listViewport_.top + 4.0f,
            card.right - 10.5f + Metrics::kScrollbarWidth,
            listViewport_.bottom - 4.0f);
        DrawThinScrollbar(
            dcTarget_,
            scrollbarTrackRect_,
            totalContentHeight_,
            listViewport_.bottom - listViewport_.top,
            scrollOffset_,
            scrollHoverT_,
            draggingScroll_,
            brush_);
    }

    void DrawPriorityRow(size_t index, const D2D1_RECT_F& rect) {
        const auto& priority = kPriorities[index];
        brush_->SetColor(Palette::kCardBg);
        dcTarget_->FillRectangle(rect, brush_);
        brush_->SetColor(Palette::kCardBorder);
        dcTarget_->DrawRectangle(rect, brush_, 0.8f);

        const auto title = D2D1::RectF(rect.left + 11.0f, rect.top + 4.0f, rect.right - 10.0f, rect.top + 30.0f);
        brush_->SetColor(Palette::kTextPrimary);
        DrawTextRect(dcTarget_, dwFactory_, typo_.ruleName, priority.name, title, brush_);
        for (int choice = 0; choice < 2; ++choice) {
            const int id = static_cast<int>(index) * 2 + choice;
            const bool isCheckbox = priority.secondToggle != nullptr;
            const bool selected = isCheckbox
                ? state_.*(choice == 0 ? priority.field : priority.secondToggle)
                : (state_.*priority.field) == (choice != 0);
            const bool hovered = hoveredTarget_ == HoverTarget::PriorityOption && hoveredItem_ == id;
            const bool pressed = pressedTarget_ == HoverTarget::PriorityOption && pressedItem_ == id;
            const auto button = PriorityOptionRect(rect, choice);
            const auto fill = pressed ? Palette::kCardPress : selected ? HexRgb(0x54412Au)
                : hovered ? Palette::kCardHover : Palette::kPanel;
            DrawCutPlate(dcTarget_, d2dFactory_, button, 4.0f, fill,
                         selected ? Palette::kBrass : Palette::kDivider, brush_);
            auto labelRect = button;
            if (isCheckbox) {
                const float top = (button.top + button.bottom - 14.0f) * 0.5f;
                const auto checkbox = D2D1::RectF(button.left + 8.0f, top, button.left + 22.0f, top + 14.0f);
                DrawMenuCheckbox(dcTarget_, checkbox, selected ? 1.0f : 0.0f, false, Palette::kBrass, brush_);
                labelRect.left = checkbox.right + 3.0f;
            } else if (selected) {
                brush_->SetColor(Palette::kBrass);
                dcTarget_->FillRectangle(D2D1::RectF(button.left + 5.0f, button.top + 6.0f,
                                                      button.left + 7.0f, button.bottom - 6.0f), brush_);
            }
            brush_->SetColor(selected || hovered ? Palette::kTextPrimary : Palette::kTextSecondary);
            DrawTextRect(dcTarget_, dwFactory_, typo_.button, priority.options[choice], labelRect, brush_);
        }
    }

    void DrawRuleRow(size_t idx, const D2D1_RECT_F& rect) {
        if (idx >= metas_.size() || idx >= cachedStrings_.size()) {
            return;
        }
        const bool isEnabled = state_.enabled[idx];
        const bool isActiveDegraded = state_.masterEnabled && isEnabled && state_.degraded[idx];
        const bool isPressed =
            (pressedTarget_ == HoverTarget::RuleRow && pressedItem_ == static_cast<int>(idx));

        const float hover = ruleHoverT_[idx];
        const auto base = isActiveDegraded ? Palette::kAmberFill : Palette::kCardBg;
        brush_->SetColor(isPressed ? Palette::kCardPress : LerpColor(base, Palette::kCardHover, hover));
        dcTarget_->FillRectangle(rect, brush_);
        brush_->SetColor(isActiveDegraded ? Palette::kAmberBorder : Palette::kCardBorder);
        dcTarget_->DrawRectangle(rect, brush_, 0.8f);

        const float toggleTop = (rect.top + rect.bottom - Metrics::kRuleToggleH) * 0.5f;
        const auto toggleRect = D2D1::RectF(rect.left+11, toggleTop, rect.left+11+Metrics::kRuleToggleW,
                                           toggleTop+Metrics::kRuleToggleH);
        DrawMenuCheckbox(dcTarget_, toggleRect, ruleAnimT_[idx], !state_.masterEnabled,
                         isActiveDegraded ? Palette::kAmber : Palette::kBrass, brush_);
        const float textLeft = toggleRect.right + 12.0f;
        const float textRight = rect.right - 9.0f;
        const auto& strs = cachedStrings_[idx];

        const float titleRight = isActiveDegraded ? textRight - 54.0f : textRight;
        const D2D1_RECT_F nameRect = D2D1::RectF(
            textLeft, rect.top + 4.0f, titleRight, rect.top + 28.0f);
        brush_->SetColor(state_.masterEnabled && isEnabled ? Palette::kTextPrimary : Palette::kTextSecondary);
        DrawTextRect(dcTarget_, dwFactory_, typo_.ruleName, strs.name.c_str(), nameRect, brush_);
        if (isActiveDegraded) {
            const D2D1_RECT_F badge = D2D1::RectF(
                titleRight + 5.0f, rect.top + 5.0f, textRight, rect.top + 24.0f);
            DrawPillBadge(dcTarget_, dwFactory_, typo_.badge, badge, L"不可用",
                          Palette::kAmberFill, Palette::kAmberBorder, Palette::kAmberText, brush_);
        }

        const D2D1_RECT_F descRect = D2D1::RectF(
            textLeft, rect.top + 27.0f, textRight, rect.top + 48.0f);
        brush_->SetColor(Palette::kTextSecondary);
        DrawTextRect(dcTarget_, dwFactory_, typo_.ruleDesc, strs.summary.c_str(), descRect, brush_);

        if (isActiveDegraded && !strs.requirement.empty()) {
            const D2D1_RECT_F reasonRect = D2D1::RectF(
                textLeft, rect.top + 46.0f, rect.right - 10.0f, rect.top + 68.0f);
            brush_->SetColor(Palette::kAmberText);
            DrawTextRect(dcTarget_, dwFactory_, typo_.requirement, strs.requirement.c_str(), reasonRect, brush_);
        }
    }

    void DrawFooterSection(const D2D1_RECT_F& card, const OperationStatus& status) {
        footerRect_ = D2D1::RectF(
            card.left+5, card.bottom-4-Metrics::kFooterHeight, card.right-5, card.bottom-4);

        // Darkened footer band (clipped cleanly by outer body layer rounded-rect mask).
        brush_->SetColor(Palette::kBgFooter);
        dcTarget_->FillRectangle(footerRect_, brush_);

        // Top hairline divider.
        brush_->SetColor(Palette::kDivider);
        dcTarget_->DrawLine(
            D2D1::Point2F(footerRect_.left + 1.0f, footerRect_.top + 0.5f),
            D2D1::Point2F(footerRect_.right - 1.0f, footerRect_.top + 0.5f),
            brush_,
            1.0f);

        const float cy = (footerRect_.top + footerRect_.bottom) * 0.5f;

        // Right keycap hint: "F8 显隐".
        const D2D1_RECT_F keycapRect = D2D1::RectF(
            footerRect_.right - 12.0f - 54.0f, cy - 9.5f, footerRect_.right - 12.0f, cy + 9.5f);
        DrawPillBadge(
            dcTarget_,
            dwFactory_,
            typo_.footerKeycap,
            keycapRect,
            L"F8 显隐",
            Palette::kKeycapFill,
            Palette::kKeycapBorder,
            Palette::kTextSecondary,
            brush_);

        const auto statusRect = D2D1::RectF(
            footerRect_.left + 12.0f, cy - 10.0f, footerRect_.left + 79.0f, cy + 10.0f);
        DrawStatusPlate(statusRect, status);
    }

    ID2D1Factory* d2dFactory_ = nullptr;
    IDWriteFactory* dwFactory_ = nullptr;
    ID2D1DCRenderTarget* dcTarget_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    ID2D1LinearGradientBrush* headerBrush_ = nullptr;
    Typography typo_{};
    LayeredSurface surface_{};

    ToggleBus* bus_ = nullptr;
    uint64_t lastGeneration_ = 0;
    std::vector<RuleMeta> metas_;
    std::vector<CachedRuleStrings> cachedStrings_;
    ToggleState state_{};
    RuntimeStats stats_{};

    float dpiScale_ = 1.0f;
    float expandedHeight_ = Metrics::kExpandedHeight;
    bool collapsed_ = false;

    // Animated interpolation states (settled -> 0% idle CPU).
    float collapseT_ = 0.0f;
    float masterAnimT_ = 1.0f;
    float masterHoverT_ = 0.0f;
    float disableAllHoverT_ = 0.0f;
    float chevronHoverT_ = 0.0f;
    float scrollHoverT_ = 0.0f;
    std::array<float, kMaxRules> ruleAnimT_{};
    std::array<float, kMaxRules> ruleHoverT_{};

    // Scrolling.
    float scrollOffset_ = 0.0f;
    float targetScrollOffset_ = 0.0f;
    float totalContentHeight_ = 0.0f;
    bool draggingScroll_ = false;

    // Computed layout rects (DIPs).
    D2D1_RECT_F cardRect_{};
    D2D1_RECT_F headerRect_{};
    bool exitRequested_ = false;
    D2D1_RECT_F exitRect_{};
    D2D1_RECT_F disableAllBtnRect_{};
    D2D1_RECT_F chevronBtnRect_{};
    D2D1_RECT_F masterRect_{};
    D2D1_RECT_F listViewport_{};
    D2D1_RECT_F scrollbarTrackRect_{};
    float scrollGrabOffset_ = 0.0f;
    D2D1_RECT_F footerRect_{};
    std::array<D2D1_RECT_F, kMenuTabCount> tabRects_{};
    size_t activeTab_ = kPriorityTab;
    std::vector<RowLayoutItem> rowItems_;

    // Hit-test interaction state.
    HoverTarget hoveredTarget_ = HoverTarget::None;
    int hoveredItem_ = -1;
    HoverTarget pressedTarget_ = HoverTarget::None;
    int pressedItem_ = -1;
};

// Live Win32 layered window controller wrapping OverlayCanvas.
class OverlayWindowHost {
public:
    OverlayWindowHost(ToggleBus* bus, HWND targetGameHwnd, bool standaloneMode, void (*userExit)() = nullptr)
        : userExit_(userExit), bus_(bus), targetGameHwnd_(targetGameHwnd), standaloneMode_(standaloneMode) {
        QueryPerformanceFrequency(&qpcFreq_);
        QueryPerformanceCounter(&lastTick_);
    }

    ~OverlayWindowHost() { Destroy(); }

    bool CreateAndShow(bool showOnStart = true) {
        HINSTANCE hInst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(WNDCLASSEXW);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &OverlayWindowHost::WndProcStatic;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kOverlayClassName;

        if (!RegisterClassExW(&wc)) {
            const DWORD err = GetLastError();
            if (err != ERROR_CLASS_ALREADY_EXISTS) {
                return false;
            }
        }

        const DWORD exStyle = WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        const DWORD style = WS_POPUP;

        hwnd_ = CreateWindowExW(
            exStyle,
            kOverlayClassName,
            L"玻璃窗 · 作战指令",
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            400,
            700,
            nullptr,
            nullptr,
            hInst,
            this);

        if (hwnd_ == nullptr) {
            return false;
        }

        const float dpi = QueryDpiScaleForWindow(hwnd_);
        canvas_.SetDpiScale(dpi);
        canvas_.BindBus(bus_);

        ComputeInitialPlacement();
        if (!canvas_.InitGraphics()) {
            Destroy();
            return false;
        }

        // Register global F8 hotkey (fallback to edge-triggered poll only if unavailable).
        hotkeyRegistered_ = (RegisterHotKey(hwnd_, kHotkeyToggleId, 0, VK_F8) != FALSE);

        // Lightweight 250ms bus/stats sync timer (does zero drawing when generation is unchanged).
        SetTimer(hwnd_, kTimerSyncId, 250, nullptr);

        PresentCurrentFrame();
        if (showOnStart) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        visible_.store(showOnStart, std::memory_order_release);
        return true;
    }

    void Destroy() {
        if (hwnd_ != nullptr) {
            KillTimer(hwnd_, kTimerAnimId);
            KillTimer(hwnd_, kTimerSyncId);
            if (hotkeyRegistered_) {
                UnregisterHotKey(hwnd_, kHotkeyToggleId);
                hotkeyRegistered_ = false;
            }
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        canvas_.ReleaseResources();
    }

    int RunMessageLoop() {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return static_cast<int>(msg.wParam);
    }

    HWND Handle() const { return hwnd_; }
    bool IsVisible() const { return visible_.load(std::memory_order_acquire); }
    bool IsCollapsed() const { return collapsed_.load(std::memory_order_acquire); }

private:
    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        OverlayWindowHost* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<OverlayWindowHost*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self != nullptr) {
                self->hwnd_ = hwnd;
            }
        } else {
            self = reinterpret_cast<OverlayWindowHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }

        if (self != nullptr) {
            return self->HandleMessage(hwnd, msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void ComputeInitialPlacement() {
        RECT workArea{0, 0, 1920, 1080};
        HMONITOR mon = nullptr;
        if (targetGameHwnd_ != nullptr && IsWindow(targetGameHwnd_)) {
            mon = MonitorFromWindow(targetGameHwnd_, MONITOR_DEFAULTTONEAREST);
        } else {
            POINT origin{0, 0};
            mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
        }
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
            workArea = mi.rcWork;
        }

        const float dpi = canvas_.DpiScale();
        const float workDipH = static_cast<float>(workArea.bottom - workArea.top) / dpi;
        canvas_.SetExpandedHeight(std::min(Metrics::kExpandedHeight, workDipH - 48.0f));

        int baseX = workArea.left + static_cast<int>(std::lround(18.0f * dpi));
        int baseY = workArea.top + static_cast<int>(std::lround(56.0f * dpi));

        if (targetGameHwnd_ != nullptr && IsWindow(targetGameHwnd_) && IsWindowVisible(targetGameHwnd_)) {
            RECT gameRc{};
            if (GetWindowRect(targetGameHwnd_, &gameRc)) {
                baseX = gameRc.left + static_cast<int>(std::lround(16.0f * dpi));
                baseY = gameRc.top + static_cast<int>(std::lround(64.0f * dpi));
            }
        }

        windowPos_.x = baseX;
        windowPos_.y = baseY;
        ClampWindowPositionToMonitor();
    }

    void MoveDragOrigin(POINT cursor) {
        const float scale = canvas_.DpiScale();
        windowPos_ = {
            cursor.x - static_cast<LONG>(std::lround(dragAnchor_.x * scale)),
            cursor.y - static_cast<LONG>(std::lround(dragAnchor_.y * scale)),
        };
    }

    void ClampWindowPositionToMonitor() {
        float pw = 0.0f;
        float ph = 0.0f;
        int pxW = 0;
        int pxH = 0;
        canvas_.ComputeDimensions(pw, ph, pxW, pxH);

        POINT center{windowPos_.x + pxW / 2, windowPos_.y + pxH / 2};
        HMONITOR mon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon == nullptr || !GetMonitorInfoW(mon, &mi)) {
            return;
        }

        const int padPx = static_cast<int>(std::lround(Metrics::kShadowPad * canvas_.DpiScale()));
        const int minX = mi.rcWork.left - padPx;
        const int maxX = std::max(minX, static_cast<int>(mi.rcWork.right) - pxW + padPx);
        const int minY = mi.rcWork.top - padPx;
        const int maxY = std::max(minY, static_cast<int>(mi.rcWork.bottom) - pxH + padPx);

        windowPos_.x = std::clamp(static_cast<int>(windowPos_.x), minX, maxX);
        windowPos_.y = std::clamp(static_cast<int>(windowPos_.y), minY, maxY);
    }

    void EnsureAnimTimer() {
        if (!animTimerRunning_ && hwnd_ != nullptr) {
            QueryPerformanceCounter(&lastTick_);
            SetTimer(hwnd_, kTimerAnimId, 16, nullptr);
            animTimerRunning_ = true;
        }
    }

    void StopAnimTimer() {
        if (animTimerRunning_ && hwnd_ != nullptr) {
            KillTimer(hwnd_, kTimerAnimId);
            animTimerRunning_ = false;
        }
    }

    void PresentCurrentFrame() {
        if (hwnd_ == nullptr) {
            return;
        }
        if (!canvas_.RenderToSurface()) {
            return;
        }
        const LayeredSurface& surf = canvas_.Surface();
        if (surf.memDc == nullptr || surf.width <= 0 || surf.height <= 0) {
            return;
        }

        if (!draggingWindow_) {
            ClampWindowPositionToMonitor();
        }

        SIZE sz{surf.width, surf.height};
        POINT ptSrc{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.BlendFlags = 0;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;

        HDC screenDc = GetDC(nullptr);
        UpdateLayeredWindow(
            hwnd_,
            screenDc,
            &windowPos_,
            &sz,
            surf.memDc,
            &ptSrc,
            0,
            &bf,
            ULW_ALPHA);
        if (screenDc != nullptr) {
            ReleaseDC(nullptr, screenDc);
        }
    }

    void ApplyVisibility(bool show) {
        if (hwnd_ == nullptr) return;
        visible_.store(show, std::memory_order_release);
        if (show) {
            canvas_.SyncFromBus(false);
            PresentCurrentFrame();
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            SetWindowPos(
                hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            StopAnimTimer();
            ShowWindow(hwnd_, SW_HIDE);
        }
    }

    void TrackMouseLeave() {
        if (!trackingMouse_ && hwnd_ != nullptr) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd_;
            if (TrackMouseEvent(&tme)) {
                trackingMouse_ = true;
            }
        }
    }

    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_MOUSEACTIVATE:
                // Critical: never steal keyboard/mouse focus from the game window.
                return MA_NOACTIVATE;

            case WM_ERASEBKGND:
                return 1;

            case WM_HOTKEY:
                if (static_cast<int>(wParam) == kHotkeyToggleId) {
                    ApplyVisibility(!visible_.load(std::memory_order_acquire));
                }
                return 0;

            case kMsgApplyVisible:
                ApplyVisibility(wParam != 0);
                return 0;

            case kMsgApplyCollapsed:
                canvas_.SetCollapsed(wParam != 0, false);
                collapsed_.store(canvas_.IsCollapsed(), std::memory_order_release);
                EnsureAnimTimer();
                return 0;

            case kMsgRequestQuit:
                Destroy();
                PostQuitMessage(0);
                return 0;

            case kMsgPresent:
                PresentCurrentFrame();
                return 0;

            case WM_DPICHANGED: {
                const UINT newDpi = HIWORD(wParam);
                if (newDpi >= 72 && newDpi <= 480) {
                    const float scale = static_cast<float>(newDpi) / 96.0f;
                    const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                    const POINT center{suggested->left + (suggested->right - suggested->left) / 2,
                                       suggested->top + (suggested->bottom - suggested->top) / 2};
                    MONITORINFO info{};
                    info.cbSize = sizeof(info);
                    if (GetMonitorInfoW(MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST), &info)) {
                        const float workHeight = static_cast<float>(info.rcWork.bottom - info.rcWork.top);
                        canvas_.SetExpandedHeight(workHeight / scale - 48.0f);
                    }
                    canvas_.SetDpiScale(scale);
                    if (draggingWindow_) {
                        POINT cursor{};
                        GetCursorPos(&cursor);
                        MoveDragOrigin(cursor);
                    } else {
                        windowPos_ = {suggested->left, suggested->top};
                    }
                    PostMessageW(hwnd, kMsgPresent, 0, 0);
                }
                return 0;
            }

            case WM_MOUSEMOVE: {
                TrackMouseLeave();
                if (draggingWindow_) {
                    POINT cur{};
                    GetCursorPos(&cur);
                    MoveDragOrigin(cur);
                    SetWindowPos(
                        hwnd, nullptr, windowPos_.x, windowPos_.y, 0, 0,
                        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                    return 0;
                }
                const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / canvas_.DpiScale();
                const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / canvas_.DpiScale();
                if (canvas_.OnMouseMove(dipX, dipY)) {
                    if (canvas_.IsDraggingScrollbar()) {
                        PresentCurrentFrame();
                    }
                    EnsureAnimTimer();
                }
                return 0;
            }

            case WM_MOUSELEAVE:
                trackingMouse_ = false;
                if (canvas_.OnMouseLeave()) {
                    EnsureAnimTimer();
                }
                return 0;

            case WM_LBUTTONDOWN: {
                const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / canvas_.DpiScale();
                const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / canvas_.DpiScale();
                const auto action = canvas_.OnMouseDown(dipX, dipY);
                if (action == OverlayCanvas::PressAction::StartWindowDrag) {
                    draggingWindow_ = true;
                    dragAnchor_ = D2D1::Point2F(dipX, dipY);
                    SetCapture(hwnd);
                } else if (action == OverlayCanvas::PressAction::HandledControl) {
                    SetCapture(hwnd);
                    PresentCurrentFrame();
                    EnsureAnimTimer();
                }
                return 0;
            }

            case WM_LBUTTONUP: {
                const bool wasDragging = draggingWindow_;
                draggingWindow_ = false;
                const float dipX = static_cast<float>(GET_X_LPARAM(lParam)) / canvas_.DpiScale();
                const float dipY = static_cast<float>(GET_Y_LPARAM(lParam)) / canvas_.DpiScale();
                const bool changed = !wasDragging && canvas_.OnMouseUp(dipX, dipY);
                if (GetCapture() == hwnd) {
                    ReleaseCapture();
                }
                if (canvas_.ExitRequested()) {
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                }
                if (changed || wasDragging) {
                    collapsed_.store(canvas_.IsCollapsed(), std::memory_order_release);
                    PresentCurrentFrame();
                    EnsureAnimTimer();
                }
                return 0;
            }

            case WM_CAPTURECHANGED:
                if (draggingWindow_) {
                    draggingWindow_ = false;
                    PresentCurrentFrame();
                }
                canvas_.CancelPointerPress();
                EnsureAnimTimer();
                return 0;

            case WM_MOUSEWHEEL: {
                const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                if (canvas_.OnMouseWheel(delta)) {
                    EnsureAnimTimer();
                }
                return 0;
            }

            case WM_TIMER:
                if (wParam == kTimerAnimId) {
                    LARGE_INTEGER now{};
                    QueryPerformanceCounter(&now);
                    float dt = 0.016f;
                    if (qpcFreq_.QuadPart > 0) {
                        dt = static_cast<float>(now.QuadPart - lastTick_.QuadPart) /
                             static_cast<float>(qpcFreq_.QuadPart);
                    }
                    lastTick_ = now;

                    const bool stillAnimating = canvas_.StepAnimations(dt);
                    PresentCurrentFrame();
                    if (!stillAnimating) {
                        StopAnimTimer();
                    }
                } else if (wParam == kTimerSyncId) {
                    // Fallback F8 poll only if RegisterHotKey failed.
                    if (!hotkeyRegistered_) {
                        const bool down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
                        if (down && !prevF8Down_) {
                            ApplyVisibility(!visible_.load(std::memory_order_acquire));
                        }
                        prevF8Down_ = down;
                    }
                    // In standalone preview mode, allow ESC to close cleanly.
                    if (standaloneMode_ && (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
                        PostMessageW(hwnd, WM_CLOSE, 0, 0);
                        return 0;
                    }
                    if (visible_.load(std::memory_order_acquire) && canvas_.SyncFromBus(false)) {
                        PresentCurrentFrame();
                        EnsureAnimTimer();
                    }
                }
                return 0;

            case WM_CLOSE:
                if (userExit_) userExit_();
                Destroy();
                PostQuitMessage(0);
                return 0;

            case WM_DESTROY:
                if (hotkeyRegistered_) {
                    UnregisterHotKey(hwnd, kHotkeyToggleId);
                    hotkeyRegistered_ = false;
                }
                hwnd_ = nullptr;
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    void (*userExit_)() = nullptr;
    ToggleBus* bus_ = nullptr;
    HWND targetGameHwnd_ = nullptr;
    bool standaloneMode_ = false;

    HWND hwnd_ = nullptr;
    OverlayCanvas canvas_{};
    POINT windowPos_{24, 64};

    bool hotkeyRegistered_ = false;
    bool prevF8Down_ = false;
    bool animTimerRunning_ = false;
    bool trackingMouse_ = false;
    bool draggingWindow_ = false;
    D2D1_POINT_2F dragAnchor_{};

    LARGE_INTEGER qpcFreq_{};
    LARGE_INTEGER lastTick_{};

    std::atomic<bool> visible_{false};
    std::atomic<bool> collapsed_{false};
};

}  // namespace

struct OverlayUi::Impl {
    ToggleBus* bus = nullptr;
    HWND targetGameHwnd = nullptr;

    std::thread uiThread;
    std::atomic<bool> running{false};
    std::atomic<bool> visible{false};
    std::atomic<bool> collapsed{false};
    std::atomic<HWND> hwnd{nullptr};

    HANDLE readyEvent = nullptr;
    bool initSuccess = false;
};

OverlayUi::OverlayUi() : impl_(std::make_unique<Impl>()) {}

OverlayUi::~OverlayUi() {
    Stop();
}

bool OverlayUi::Start(ToggleBus* bus, HWND targetGameHwnd, void (*userExit)(), bool showOnStart) {
    if (bus == nullptr) {
        return false;
    }
    if (impl_->running.load(std::memory_order_acquire)) {
        return true;
    }

    impl_->bus = bus;
    impl_->targetGameHwnd = targetGameHwnd;
    impl_->initSuccess = false;
    impl_->hwnd.store(nullptr, std::memory_order_release);
    impl_->readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (impl_->readyEvent == nullptr) {
        return false;
    }

    impl_->uiThread = std::thread([this,userExit,showOnStart]() {
        ScopedOverlayDpi dpi;
        ScopedComInit com;
        OverlayWindowHost host(impl_->bus, impl_->targetGameHwnd, false, userExit);
        const bool created = host.CreateAndShow(showOnStart);
        impl_->initSuccess = created;
        if (created) {
            impl_->hwnd.store(host.Handle(), std::memory_order_release);
            impl_->visible.store(showOnStart, std::memory_order_release);
            impl_->collapsed.store(false, std::memory_order_release);
            impl_->running.store(true, std::memory_order_release);
        }
        SetEvent(impl_->readyEvent);

        if (created) {
            host.RunMessageLoop();
        }
        impl_->hwnd.store(nullptr, std::memory_order_release);
        impl_->visible.store(false, std::memory_order_release);
        impl_->running.store(false, std::memory_order_release);
    });

    WaitForSingleObject(impl_->readyEvent, 5000);
    CloseHandle(impl_->readyEvent);
    impl_->readyEvent = nullptr;

    if (!impl_->initSuccess) {
        if (impl_->uiThread.joinable()) {
            impl_->uiThread.join();
        }
        return false;
    }
    return true;
}

void OverlayUi::Stop() {
    if (!impl_) {
        return;
    }
    HWND h = impl_->hwnd.load(std::memory_order_acquire);
    if (h != nullptr && IsWindow(h)) {
        PostMessageW(h, kMsgRequestQuit, 0, 0);
    }
    if (impl_->uiThread.joinable()) {
        impl_->uiThread.join();
    }
    impl_->running.store(false, std::memory_order_release);
    impl_->visible.store(false, std::memory_order_release);
    impl_->hwnd.store(nullptr, std::memory_order_release);
}

void OverlayUi::SetVisible(bool visible) {
    impl_->visible.store(visible, std::memory_order_release);
    HWND h = impl_->hwnd.load(std::memory_order_acquire);
    if (h != nullptr && IsWindow(h)) {
        PostMessageW(h, kMsgApplyVisible, visible ? 1 : 0, 0);
    }
}

void OverlayUi::ToggleVisible() {
    SetVisible(!IsVisible());
}

bool OverlayUi::IsVisible() const {
    HWND window = impl_->hwnd.load(std::memory_order_acquire);
    return window && IsWindowVisible(window);
}

void OverlayUi::SetCollapsed(bool collapsed) {
    impl_->collapsed.store(collapsed, std::memory_order_release);
    HWND h = impl_->hwnd.load(std::memory_order_acquire);
    if (h != nullptr && IsWindow(h)) {
        PostMessageW(h, kMsgApplyCollapsed, collapsed ? 1 : 0, 0);
    }
}

bool OverlayUi::IsCollapsed() const {
    return impl_->collapsed.load(std::memory_order_acquire);
}

bool OverlayUi::IsRunning() const {
    return impl_->running.load(std::memory_order_acquire);
}

bool OverlayUi::RenderOnceToPngOrBmp(const wchar_t* outPath, bool collapsed) const {
    return RenderSnapshotToFile(impl_->bus, outPath, collapsed, 1.0f);
}

bool OverlayUi::RenderSnapshotToFile(ToggleBus* bus,
                                     const wchar_t* outPath,
                                     bool collapsed,
                                     float dpiScale) {
    if (bus == nullptr || outPath == nullptr || outPath[0] == L'\0') {
        return false;
    }
    ScopedComInit com;
    if (!com.Ok()) return false;
    OverlayCanvas canvas;
    canvas.SetDpiScale(dpiScale);
    canvas.SetCollapsed(collapsed, true);
    canvas.BindBus(bus);
    if (!canvas.RenderToSurface()) {
        return false;
    }

    const LayeredSurface& surf = canvas.Surface();
    if (surf.bits == nullptr || surf.width <= 0 || surf.height <= 0) {
        return false;
    }

    const auto* pixels = static_cast<const uint8_t*>(surf.bits);
    if (EndsWithCaseInsensitive(outPath, L".bmp")) {
        return SavePremultipliedBgraToBmp(pixels, surf.width, surf.height, outPath);
    }
    return SavePremultipliedBgraToPng(pixels, surf.width, surf.height, outPath);
}

int OverlayUi::RunStandalonePreview(ToggleBus* bus) {
    ScopedOverlayDpi dpi;
    if (bus == nullptr) {
        return 1;
    }
    impl_->bus = bus;
    ScopedComInit com;
    OverlayWindowHost host(bus, nullptr, true);
    if (!host.CreateAndShow()) {
        return 1;
    }
    impl_->hwnd.store(host.Handle(), std::memory_order_release);
    impl_->running.store(true, std::memory_order_release);
    impl_->visible.store(true, std::memory_order_release);

    const int rc = host.RunMessageLoop();

    impl_->hwnd.store(nullptr, std::memory_order_release);
    impl_->running.store(false, std::memory_order_release);
    impl_->visible.store(false, std::memory_order_release);
    return rc;
}

}  // namespace smartp
