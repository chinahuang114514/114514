#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "smartp/overlay_ui.h"
#include "smartp/toggles.h"

#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>

namespace {

void EnablePerMonitorDpiAwareness() {
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 != nullptr) {
        auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (fn != nullptr) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            return;
        }
    }
    SetProcessDPIAware();
}

void PrintUsage() {
    std::wprintf(
        L"SmartP.UiPreview — Standalone Direct2D Overlay Preview & Snapshot Harness\n"
        L"Usage:\n"
        L"  SmartP.UiPreview.exe                                    Launch interactive overlay (F8 toggle, ESC quit)\n"
        L"  SmartP.UiPreview.exe --snapshot <out.png>               Render expanded overlay to PNG/BMP\n"
        L"  SmartP.UiPreview.exe --collapsed-snapshot <out.png>     Render collapsed 236x42 pill to PNG/BMP\n"
        L"  SmartP.UiPreview.exe --all-off-snapshot <out.png>       Render all-off native-bypass state to PNG/BMP\n"
        L"  --scenario <battle|standby|unavailable|all-unavailable|no-rules|master-off>\n"
        L"  SmartP.UiPreview.exe --dpi <scale>                      Override DPI scale (default 1.0)\n");
}

void PopulatePreviewBus(smartp::ToggleBus& bus, const std::wstring& scenario) {
    bus.InitFromRegistry();

    smartp::RuntimeStats stats{};
    stats.selfCheckOk = true;
    stats.hooksInstalled = scenario != L"unavailable";
    stats.inBattle = scenario == L"battle";
    if (stats.inBattle) {
        stats.resolvedCount = 16;
        stats.ruleHitCount = 2;
        stats.fallbackNativeCount = 1;
        stats.overrideCount = 4;
    }
    // Diagnostic strings deliberately differ from the public UI copy.
    smartp::CopyCStringTrunc(stats.lastStatusUtf8, smartp::kMaxLastStatusBytes,
                           "PREVIEW_DIAGNOSTIC_NOT_FOR_DISPLAY");
    bus.UpdateStats(stats);

    const int ruleIndex = bus.FindRuleIndex("core.steal");
    if (ruleIndex >= 0 && scenario == L"battle") {
        bus.SetDegraded(static_cast<size_t>(ruleIndex), true, "PREVIEW_INTERNAL_RULE_DIAGNOSTIC");
    }
    if (scenario == L"all-unavailable") {
        const auto state = bus.GetSnapshot();
        for (size_t i = 0; i < state.ruleCount; ++i) {
            if (state.enabled[i]) {
                bus.SetDegraded(i, true, "PREVIEW_INTERNAL_RULE_DIAGNOSTIC");
            }
        }
    }
    if (scenario == L"master-off") {
        bus.SetMaster(false);
    } else if (scenario == L"no-rules") {
        bus.DisableAll();
        bus.SetMaster(true);
    }
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    EnablePerMonitorDpiAwareness();

    std::wstring expandedOut;
    std::wstring collapsedOut;
    std::wstring allOffOut;
    float dpiScale = 1.0f;
    std::wstring scenario = L"battle";

    for (int i = 1; i < argc; ++i) {
        const wchar_t* arg = argv[i];
        if (std::wcscmp(arg, L"--help") == 0 || std::wcscmp(arg, L"-h") == 0) {
            PrintUsage();
            return 0;
        }
        if (std::wcscmp(arg, L"--snapshot") == 0 && i + 1 < argc) {
            expandedOut = argv[++i];
            continue;
        }
        if (std::wcscmp(arg, L"--collapsed-snapshot") == 0 && i + 1 < argc) {
            collapsedOut = argv[++i];
            continue;
        }
        if (std::wcscmp(arg, L"--all-off-snapshot") == 0 && i + 1 < argc) {
            allOffOut = argv[++i];
            continue;
        }
        if (std::wcscmp(arg, L"--scenario") == 0 && i + 1 < argc) {
            scenario = argv[++i];
            if (scenario != L"battle" && scenario != L"standby" &&
                scenario != L"unavailable" && scenario != L"all-unavailable" &&
                scenario != L"no-rules" && scenario != L"master-off") {
                PrintUsage();
                return 2;
            }
            continue;
        }
        if (std::wcscmp(arg, L"--dpi") == 0 && i + 1 < argc) {
            const float parsed = static_cast<float>(std::wcstod(argv[++i], nullptr));
            if (parsed >= 0.75f && parsed <= 3.0f) {
                dpiScale = parsed;
            }
            continue;
        }
        std::fwprintf(stderr, L"[SmartP.UiPreview] Unknown or incomplete option: %ls\n", arg);
        PrintUsage();
        return 2;
    }

    smartp::ToggleBus bus;
    PopulatePreviewBus(bus, scenario);

    const bool headless = !expandedOut.empty() || !collapsedOut.empty() || !allOffOut.empty();
    if (headless) {
        bool allOk = true;
        if (!expandedOut.empty()) {
            const bool ok = smartp::OverlayUi::RenderSnapshotToFile(&bus, expandedOut.c_str(), false, dpiScale);
            std::wprintf(L"[SmartP.UiPreview] Expanded snapshot -> %ls : %ls\n",
                         expandedOut.c_str(), ok ? L"OK" : L"FAILED");
            allOk = allOk && ok;
        }
        if (!collapsedOut.empty()) {
            const bool ok = smartp::OverlayUi::RenderSnapshotToFile(&bus, collapsedOut.c_str(), true, dpiScale);
            std::wprintf(L"[SmartP.UiPreview] Collapsed snapshot -> %ls : %ls\n",
                         collapsedOut.c_str(), ok ? L"OK" : L"FAILED");
            allOk = allOk && ok;
        }
        if (!allOffOut.empty()) {
            bus.DisableAll();
            const bool ok = smartp::OverlayUi::RenderSnapshotToFile(&bus, allOffOut.c_str(), false, dpiScale);
            std::wprintf(L"[SmartP.UiPreview] All-off snapshot -> %ls : %ls\n",
                         allOffOut.c_str(), ok ? L"OK" : L"FAILED");
            allOk = allOk && ok;
        }
        return allOk ? 0 : 1;
    }

    std::wprintf(L"[SmartP.UiPreview] Interactive overlay running (%zu rules). Press F8 to toggle, ESC to quit.\n",
                 bus.RuleCount());
    smartp::OverlayUi ui;
    return ui.RunStandalonePreview(&bus);
}
