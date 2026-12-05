#include "smartp/bootstrap.h"

#include "smartp/auto_press.h"
#include "smartp/config.h"
#include "smartp/crash_diag.h"
#include "smartp/diag.h"
#include "smartp/hooks.h"
#include "smartp/log.h"
#include "smartp/overlay_ui.h"
#include "smartp/platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <mutex>

namespace smartp {

namespace {

ToggleBus g_toggleBus;
Il2CppRuntime g_il2cppRuntime;
GameBindings g_bindings;
SelfCheckOutcome g_selfCheckOutcome;
OverlayUi g_overlayUi;

std::mutex g_lifecycleMutex;
std::mutex g_errorMutex;
std::string g_lastError;

HANDLE g_initThread = nullptr;
void* g_selfModuleHandle = nullptr;
std::atomic<bool> g_stopRequested{false};
std::atomic<bool> g_runtimeReady{false};
size_t g_persistCallbackToken = 0;

void SetLastBootstrapError(const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_errorMutex);
    g_lastError = msg;
}

struct WindowSearchCtx {
    DWORD pid = 0;
    HWND found = nullptr;
};

BOOL CALLBACK EnumGameWindowProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<WindowSearchCtx*>(lParam);
    if (ctx == nullptr) {
        return FALSE;
    }
    DWORD windowPid = 0;
    GetWindowThreadProcessId(hwnd, &windowPid);
    if (windowPid != ctx->pid) {
        return TRUE;
    }
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr) {
        return TRUE;
    }
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || (rc.right - rc.left) < 320 || (rc.bottom - rc.top) < 240) {
        return TRUE;
    }
    ctx->found = hwnd;
    return FALSE;
}

HWND FindCurrentProcessGameWindow() {
    WindowSearchCtx ctx{};
    ctx.pid = GetCurrentProcessId();
    EnumWindows(&EnumGameWindowProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

bool WaitForGameAssemblyModule(uint32_t maxWaitMs) {
    constexpr uint32_t kPollMs = 200;
    uint32_t waited = 0;
    while (!g_stopRequested.load(std::memory_order_acquire)) {
        ModuleInfo mod{};
        if (GetModuleInfoByName("GameAssembly.dll", mod) && mod.IsValid()) {
            return true;
        }
        if (waited >= maxWaitMs) {
            return false;
        }
        Sleep(kPollMs);
        waited += kPollMs;
    }
    return false;
}

DWORD WINAPI BootstrapWorkerThread(LPVOID /*param*/) {
    InstallBridgeCrashDiagnostics(g_selfModuleHandle);
    ScopedBridgeBreadcrumb bootScope("bootstrap_init");
    try {
    // 1. Configure thread-safe ring-buffered file logger (%LOCALAPPDATA%\SmartP\smartp.log).
    LoggerConfig logCfg{};
    logCfg.enableFile = true;
    logCfg.enableStderr = false;
    logCfg.enableMemorySink = true;
    logCfg.minLevel = LogLevel::Info;
    Logger::Global().Configure(logCfg);
    LogInfo("bootstrap", "SmartP v2 runtime bootstrap starting (crash diagnostics armed).");
    Logger::Global().Flush();

    // Selection preferences belong to the desktop strategy plugin. The legacy
    // API can still disable dispatch for the current session.
    g_toggleBus.InitFromRegistry();

    g_toggleBus.SetRuntimeFlags(false, false, false, u8"正在初始化自检...");

    // 3. Wait briefly for GameAssembly.dll to finish loading (aborts immediately on shutdown).
    SetBridgeBreadcrumb("bootstrap_wait_gameassembly");
    if (!WaitForGameAssemblyModule(15000)) {
        if (g_stopRequested.load(std::memory_order_acquire)) {
            return 0;
        }
        const std::string err = "GameAssembly.dll not loaded within timeout; fail-closed with ZERO hooks.";
        SetLastBootstrapError(err);
        LogError("bootstrap", err);
        g_toggleBus.SetRuntimeFlags(false, false, false, u8"自检失败：未检测到 GameAssembly");
        g_overlayUi.Start(&g_toggleBus, FindCurrentProcessGameWindow());
        return 0;
    }

    if (g_stopRequested.load(std::memory_order_acquire)) {
        return 0;
    }

    // 4. Execute Fail-Closed Runtime Self-Check.
    SetBridgeBreadcrumb("bootstrap_selfcheck");
    SelfCheckOutcome outcome = RunRuntimeSelfCheck(g_il2cppRuntime, g_bindings);
    {
        std::lock_guard<std::mutex> lock(g_lifecycleMutex);
        g_selfCheckOutcome = outcome;
    }

    if (!outcome.ok) {
        // Hard Constraint #5: install ZERO hooks and keep selfCheckOk = false.
        SetLastBootstrapError(outcome.summary);
        g_runtimeReady.store(false, std::memory_order_release);
        g_toggleBus.SetRuntimeFlags(false, false, false, u8"自检失败 · 已停止接管");
        LogError("bootstrap", "Self-check failed; ZERO hooks installed. Overlay UI will display error status.");
        g_overlayUi.Start(&g_toggleBus, FindCurrentProcessGameWindow());
        return 0;
    }

    if (g_stopRequested.load(std::memory_order_acquire)) {
        return 0;
    }

    // 5. Install BattleObjectManager singleton capture hooks + P-key AutoSelect hooks.
    SetBridgeBreadcrumb("bootstrap_install_hooks");
    InstallSingletonCaptureHooks(g_bindings);
    const bool hooksOk = InstallAutoSelectHooks(g_bindings);
    if (!hooksOk) {
        // Fail-closed rollback: remove singleton capture hooks too if P-key hooks failed.
        RemoveSingletonCaptureHooks();
        const std::string err = "P-key hook installation failed; rolled back all hooks (fail-closed).";
        SetLastBootstrapError(err);
        g_runtimeReady.store(false, std::memory_order_release);
        g_toggleBus.SetRuntimeFlags(false, false, false, u8"挂钩失败 · 已回落原版");
        LogError("bootstrap", err);
        g_overlayUi.Start(&g_toggleBus, FindCurrentProcessGameWindow());
        return 0;
    }

    SetLastBootstrapError("");

    diag::DumpClassMembers(g_bindings.kSkillModel, "SkillModel");
    diag::DumpClassMembers(g_bindings.kSkillDataModel, "SkillDataModel");
    diag::DumpSkillKeywordTable();
    g_runtimeReady.store(true, std::memory_order_release);
    StartAutoPress();
    g_toggleBus.SetRuntimeFlags(true,
                                true,
                                IsBattleObjectManagerActive(),
                                g_bindings.writePathAvailable ? u8"已就绪 · 进战后按 P 生效"
                                                              : u8"写入接口降级 · 本回合回落原版");

    // Write path unavailable -> every turn is native. Surface it in the UI as "degraded"
    // on every rule (amber badge + reason), and via SmartPGetLastError().
    if (!g_bindings.writePathAvailable) {
        SetLastBootstrapError(g_bindings.writePathDisabledReason);
        const size_t n = g_toggleBus.RuleCount();
        for (size_t i = 0; i < n; ++i) {
            g_toggleBus.SetDegraded(i, true, u8"写入接口未通过自检，本回合全部回落原版");
        }
    }

    // 6. Launch independent Direct2D layered overlay UI on its dedicated thread.
    SetBridgeBreadcrumb("bootstrap_overlay_start");
    HWND gameHwnd = FindCurrentProcessGameWindow();
    if (!g_overlayUi.Start(&g_toggleBus, gameHwnd)) {
        LogWarn("bootstrap", "Overlay UI failed to start; P-key hooks remain active.");
    } else {
        LogInfo("bootstrap", "SmartP v2 ready (self-check OK, hooks installed, Direct2D overlay active).");
    }

    SetBridgeBreadcrumb("idle");
    return 0;
    } catch (const std::exception& ex) {
        ReportBridgeCaughtException("bootstrap_exception", ex.what());
        SetLastBootstrapError(std::string("Bootstrap C++ exception: ") + ex.what());
        g_runtimeReady.store(false, std::memory_order_release);
        return 0;
    } catch (...) {
        ReportBridgeCaughtException("bootstrap_exception", "unknown C++ exception during bootstrap");
        SetLastBootstrapError("Bootstrap unknown C++ exception");
        g_runtimeReady.store(false, std::memory_order_release);
        return 0;
    }
}

}  // namespace

void StartRuntimeBootstrap(void* moduleHandle) {
    std::lock_guard<std::mutex> lock(g_lifecycleMutex);
    if (g_initThread != nullptr) {
        return;
    }
    g_selfModuleHandle = moduleHandle;
    g_stopRequested.store(false, std::memory_order_release);
    g_runtimeReady.store(false, std::memory_order_release);
    g_initThread = CreateThread(nullptr, 0, &BootstrapWorkerThread, nullptr, 0, nullptr);
}

void ShutdownRuntimeBootstrap() {
    g_stopRequested.store(true, std::memory_order_release);
    g_runtimeReady.store(false, std::memory_order_release);

    HANDLE threadToJoin = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_lifecycleMutex);
        threadToJoin = g_initThread;
        g_initThread = nullptr;
    }

    if (threadToJoin != nullptr) {
        WaitForSingleObject(threadToJoin, 3000);
        CloseHandle(threadToJoin);
    }

    if (g_persistCallbackToken != 0) {
        g_toggleBus.RemoveChangeCallback(g_persistCallbackToken);
        g_persistCallbackToken = 0;
    }

    StopAutoPress();
    g_overlayUi.Stop();
    RemoveAutoSelectHooks();
    RemoveSingletonCaptureHooks();
    g_il2cppRuntime.Reset();

    g_toggleBus.SetRuntimeFlags(false, false, false);
    LogInfo("bootstrap", "SmartP v2 shutdown complete.");
    UninstallBridgeCrashDiagnostics();
    Logger::Global().Shutdown();
}

ToggleBus& GetGlobalToggleBus() {
    return g_toggleBus;
}

Il2CppRuntime& GetGlobalIl2CppRuntime() {
    return g_il2cppRuntime;
}

const GameBindings& GetGlobalBindings() {
    return g_bindings;
}

const SelfCheckOutcome& GetLastSelfCheckOutcome() {
    return g_selfCheckOutcome;
}

bool IsRuntimeReady() noexcept {
    return g_runtimeReady.load(std::memory_order_acquire) && AreAutoSelectHooksInstalled();
}

std::string GetLastBootstrapError() {
    std::lock_guard<std::mutex> lock(g_errorMutex);
    return g_lastError;
}

void ToggleOverlayFromApi() {
    g_overlayUi.ToggleVisible();
}

void SetOverlayVisibleFromApi(bool visible) {
    g_overlayUi.SetVisible(visible);
}

}  // namespace smartp
