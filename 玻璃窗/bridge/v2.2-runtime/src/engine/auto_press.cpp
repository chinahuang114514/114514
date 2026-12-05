#include "smartp/auto_press.h"

#include "smartp/bootstrap.h"
#include "smartp/crash_diag.h"
#include "smartp/log.h"
#include "smartp/platform.h"
#include "smartp/safe_call.h"
#include "smartp/state_reader.h"

#include <windows.h>

#include <atomic>
#include <string>

namespace smartp {
namespace {

constexpr DWORD kPollMs = 200;
constexpr DWORD kMinGapMs = 1200;
// A press that lands while the turn banner / input lock is up is swallowed by the
// game, so keep retrying until the hook reports that the command phase was reached.
constexpr DWORD kRetryMs = 900;
constexpr int kMaxAttempts = 4;
constexpr WORD kAutoSelectKey = 'P';

std::atomic<bool> g_running{false};
std::atomic<uint64_t> g_hookSeq{0};
HANDLE g_thread = nullptr;

// 默认手动按 P；仅当 %LOCALAPPDATA%\SmartP\auto-press.flag 存在时才启用每回合自动按 P。
bool IsAutoPressOptInEnabled() {
    wchar_t localApp[MAX_PATH] = {};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return false;
    }
    std::wstring flagPath(localApp, len);
    flagPath += L"\\SmartP\\auto-press.flag";
    const DWORD attrs = GetFileAttributesW(flagPath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadRound(void* stageController, int& outRound) {
    if (stageController == nullptr) {
        return false;
    }
    int32_t raw = 0;
    const auto* base = reinterpret_cast<const uint8_t*>(stageController);
    if (SafeReadObfuscatedInt16(base + verified_layout::kStageCurrentRoundOffset, raw) && raw > 0) {
        outRound = raw;
        return true;
    }
    return false;
}

bool ThisProcessOwnsForeground() {
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    return pid == GetCurrentProcessId();
}

void SendAutoSelectKey() {
    INPUT input[2] = {};
    input[0].type = INPUT_KEYBOARD;
    input[0].ki.wVk = kAutoSelectKey;
    input[1].type = INPUT_KEYBOARD;
    input[1].ki.wVk = kAutoSelectKey;
    input[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, input, sizeof(INPUT));
}

DWORD WINAPI Worker(LPVOID) {
    try {
    int drivenRound = -1;
    int attempts = 0;
    DWORD lastSendTick = 0;
    uint64_t seqAtSend = 0;
    bool announced = false;
    bool lastOptIn = IsAutoPressOptInEnabled();
    LogInfo("auto-p", lastOptIn
                          ? "自动按 P 已开启（可通过「策略 → 回合自动按 P」实时切换）"
                          : "自动按 P 默认关闭（手动按 P 模式；可在「策略 → 回合自动按 P」实时开启）");

    while (g_running.load(std::memory_order_acquire)) {
        Sleep(kPollMs);
        const bool optIn = IsAutoPressOptInEnabled();
        if (optIn != lastOptIn) {
            lastOptIn = optIn;
            drivenRound = -1;
            attempts = 0;
            LogInfo("auto-p", optIn ? "自动按 P 已实时开启" : "自动按 P 已实时关闭（切换为手动按 P 模式）");
        }
        if (!optIn) {
            continue;
        }
        if (!IsRuntimeReady()) {
            continue;
        }
        const GameBindings& bindings = GetGlobalBindings();
        void* stageController = AcquireStageController(bindings);
        if (stageController == nullptr) {
            drivenRound = -1;
            attempts = 0;
            continue;
        }

        int32_t phase = 0;
        uint8_t allowed = 0;
        if (!SafeReadAt<int32_t>(stageController, verified_layout::kStagePhaseOffset, phase) ||
            !SafeReadAt<uint8_t>(stageController, verified_layout::kStageAllowedActionOffset, allowed)) {
            continue;
        }
        if (phase != verified_layout::kCommandPhaseStateValue || allowed == 0) {
            continue;
        }

        int round = 0;
        const bool haveRound = ReadRound(stageController, round);
        if (haveRound && round != drivenRound) {
            drivenRound = round;
            attempts = 0;
        }
        if (attempts >= kMaxAttempts) {
            continue;
        }
        if (attempts > 0) {
            // The hook reached the command phase: the key was accepted, stop pressing.
            if (g_hookSeq.load(std::memory_order_acquire) != seqAtSend) {
                continue;
            }
            if (GetTickCount() - lastSendTick < kRetryMs) {
                continue;
            }
        } else if (GetTickCount() - lastSendTick < kMinGapMs) {
            continue;
        }
        // Sending input to a window that is not focused would go to whatever the
        // player is using instead, so skip and retry while the phase persists.
        if (!ThisProcessOwnsForeground()) {
            continue;
        }

        seqAtSend = g_hookSeq.load(std::memory_order_acquire);
        SendAutoSelectKey();
        ++attempts;
        lastSendTick = GetTickCount();
        if (!announced) {
            announced = true;
            LogInfo("auto-p", "自动按 P 已生效（首次触发）");
        } else {
            LogInfo("auto-p", "自动按 P: round " + std::to_string(round) +
                                  (attempts > 1 ? " 第 " + std::to_string(attempts) + " 次" : ""));
        }
    }
    return 0;
    } catch (const std::exception& ex) {
        ReportBridgeCaughtException("auto_press_exception", ex.what());
        return 0;
    } catch (...) {
        ReportBridgeCaughtException("auto_press_exception", "unknown C++ exception in auto_press worker");
        return 0;
    }
}

}  // namespace

void NoteAutoSelectHook() noexcept {
    g_hookSeq.fetch_add(1, std::memory_order_release);
}

void StartAutoPress() noexcept {
    if (g_thread != nullptr) {
        return;
    }
    g_running.store(true, std::memory_order_release);
    g_thread = CreateThread(nullptr, 0, &Worker, nullptr, 0, nullptr);
}

void StopAutoPress() noexcept {
    g_running.store(false, std::memory_order_release);
    g_thread = nullptr;
}

}  // namespace smartp