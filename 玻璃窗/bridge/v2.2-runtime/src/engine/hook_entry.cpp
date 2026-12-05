#include "smartp/hooks.h"

#include "smartp/apply.h"
#include "smartp/auto_press.h"
#include "smartp/bootstrap.h"
#include "smartp/crash_diag.h"
#include "smartp/decider.h"
#include "smartp/log.h"
#include "smartp/x64_hook.h"

#include <atomic>
#include <chrono>
#include <mutex>

namespace smartp {

namespace {

using AutoSelectFn = void(__fastcall*)(void* autoTargetMgr, void* unusedRdx);

std::mutex g_hookMutex;
X64InlineHook g_hookWinRate;
X64InlineHook g_hookMaxDmg;
std::atomic<bool> g_hooksInstalled{false};

// Re-entrancy guard per thread so trampoline invocation can never recurse into SmartP.
thread_local bool t_inAutoSelectDetour = false;

struct ScopedReentrancyGuard {
    bool entered = false;
    ScopedReentrancyGuard() noexcept {
        if (!t_inAutoSelectDetour) {
            t_inAutoSelectDetour = true;
            entered = true;
        }
    }
    ~ScopedReentrancyGuard() noexcept {
        if (entered) {
            t_inAutoSelectDetour = false;
        }
    }
};

void DispatchAutoSelect(void* autoTargetMgr,
                        void* unusedRdx,
                        AutoSelectMode mode,
                        AutoSelectFn originalFn) {
    if (originalFn == nullptr) {
        return;
    }

    ScopedReentrancyGuard guard;
    if (!guard.entered) {
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }

    ScopedBridgeBreadcrumb breadcrumb("p_key_gate", -1, AutoSelectModeToString(mode));
    bool nativeCalled = false;
    try {

    const GameBindings& bindings = GetGlobalBindings();
    ToggleBus& bus = GetGlobalToggleBus();

    // =========================================================================
    // Hard Constraint #6: All-Off Bit-Exact Native Equivalence & Strict Gating
    // =========================================================================

    // 1. FIRST replicate native command-phase gate via Singleton<StageController>._instance:
    //    _phase (+0x80) == 0xB (WAIT_COMMAND) && _isAllowedPlayerAction (+0x50) != 0.
    if (!CheckAutoSelectCommandPhaseGate(autoTargetMgr, bindings)) {
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }
    // The auto-press thread only knows the key reached the game when this fires.
    NoteAutoSelectHook();

    // 2. Check SchemaCraft ("图式构筑") / Limtochess modular stage -> mandatory native passthrough.
    if (DetectSchemaBuildMode(autoTargetMgr, bindings)) {
        LogInfo("hooks", "Bypassing to native: SchemaCraft / Limtochess active");
        bus.SetLastStatus(u8"原版直通：图式构筑模式");
        bus.AddDecisionStats(0, 0, 0, 1, 0);
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }

    // 3. Check All-Off toggle state BEFORE touching any battle memory:
    //    If `!masterEnabled || !AnyRuleOrCoreEnabled()`, immediately call original trampoline
    //    with ZERO snapshot reads and ZERO writes.
    const ToggleState toggles = bus.GetSnapshot();
    if (!toggles.masterEnabled || !toggles.AnyRuleOrCoreEnabled()) {
        const char* reasonLog = !toggles.masterEnabled ? "master toggle OFF" : "all rules & core switches OFF";
        LogInfo("hooks",
                std::string("P-key (") + AutoSelectModeToString(mode) + ") passthrough: " + reasonLog);
        bus.SetLastStatus(u8"已切原版模式（全关直通）");
        bus.AddDecisionStats(0, 0, 0, 1, 0);
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }

    // 3b. Write path disabled by self-check (pinned write-method argc mismatch / missing):
    //     no snapshot, no decision, no writes — pure native.
    if (!bindings.writePathAvailable) {
        LogWarn("hooks", bindings.writePathDisabledReason.empty() ? std::string("apply disabled")
                                                                  : bindings.writePathDisabledReason);
        bus.SetLastStatus(u8"写入接口降级 · 本回合回落原版");
        bus.AddDecisionStats(0, 0, 0, 1, 0);
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();

    // 4. Read-only single-frame snapshot capture on game thread (Hard Boundary #2).
    SetBridgeBreadcrumb("snapshot_capture", -1, AutoSelectModeToString(mode));
    CaptureContext ctx;
    if (!BuildTurnSnapshot(autoTargetMgr, bindings, ctx) || !ctx.valid) {
        const std::string& reason = ctx.failureReason.empty() ? std::string("snapshot invalid") : ctx.failureReason;
        const char* statusUi = ctx.statusUtf8.empty() ? u8"原版直通：未读到战斗单位" : ctx.statusUtf8.c_str();
        LogWarn("hooks",
                std::string("P-key (") + AutoSelectModeToString(mode) + ") fallback native: " + reason);
        bus.SetRuntimeFlags(true, g_hooksInstalled.load(std::memory_order_acquire), IsBattleObjectManagerActive(), statusUi);
        bus.AddDecisionStats(0, 0, 0, 1, 0);
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }

    // Update live in-battle status indicator.
    bus.SetRuntimeFlags(true, g_hooksInstalled.load(std::memory_order_acquire), true);

    // 5. Pure 5-stage decision engine (Hard Boundary #1: zero memory/Windows access).
    SetBridgeBreadcrumb("pipe_decide", ctx.snapshot.round, AutoSelectModeToString(mode));
    ToggleState degradedOut = toggles;
    const TurnPlan plan = DecideTurn(ctx.snapshot, toggles, mode, &degradedOut);
    bus.ApplyDegradedFromState(degradedOut);

    // 6. If DecideTurn produced zero overrides, immediately invoke original trampoline
    //    WITHOUT calling ApplyTurnPlan().
    if (!plan.HasAnyOverride()) {
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        bus.SetLastStatus(u8"本轮未命中规则 · 交还原版");
        bus.AddDecisionStats(ctx.snapshot.mySlots.size(), 0, ctx.snapshot.mySlots.size(), 1, 0);
        LogInfo("decision",
                FormatTurnSummaryLine(ctx.snapshot.round,
                                      AutoSelectModeToString(mode),
                                      ctx.snapshot.mySlots.size(),
                                      0,
                                      0,
                                      ctx.snapshot.mySlots.size(),
                                      elapsedMs));
        originalFn(autoTargetMgr, unusedRdx);
        return;
    }

    // 7. Invoke native SelectByWinRate/SelectByMaxDmg first so every Native-planned slot
    //    receives exact native selection and internal structures are cleanly initialized,
    //    then overlay ONLY the planned overrides through Hard Boundary #3 (`ApplyTurnPlan`).
    SetBridgeBreadcrumb("native_base_call", ctx.snapshot.round, AutoSelectModeToString(mode));
    nativeCalled = true;
    originalFn(autoTargetMgr, unusedRdx);

    SetBridgeBreadcrumb("apply_plan", ctx.snapshot.round, AutoSelectModeToString(mode));
    const ApplyResult applied = ApplyTurnPlan(autoTargetMgr, bindings, ctx, plan);

    // 8. Whole-turn rollback: ApplyTurnPlan already cleaned up equipped defense & DeselectAllSin;
    //    re-run originalFn so the entire turn returns to pure native.
    if (applied.rollbackRequired) {
        originalFn(autoTargetMgr, unusedRdx);
        bus.SetLastStatus(u8"写入异常已回滚 · 本轮交还原版");
        bus.AddDecisionStats(plan.actions.size(), 0, plan.actions.size(), plan.actions.size(), 0);
        LogWarn("decision",
                "Round " + std::to_string(ctx.snapshot.round) + ": " +
                    std::to_string(applied.failedOverrides) +
                    " override(s) failed; re-ran native for the whole turn (rollback).");
        return;
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

    const size_t totalSlots = plan.actions.size();
    const size_t fallbackSlots = applied.skippedNative + applied.failedOverrides;
    const size_t ruleHits = static_cast<size_t>(plan.ruleHitCount > 0 ? plan.ruleHitCount : 0);
    const size_t misses = (totalSlots > applied.appliedOverrides) ? (totalSlots - applied.appliedOverrides) : 0;

    {
        const std::string statusLine =
            std::string(u8"已接管 · 改写 ") + std::to_string(applied.appliedOverrides) +
            u8" 槽（规则触发 " + std::to_string(ruleHits) + u8"）";
        bus.SetLastStatus(statusLine.c_str());
    }
    bus.AddDecisionStats(totalSlots, ruleHits, misses, fallbackSlots, applied.appliedOverrides);

    LogInfo("decision",
            FormatTurnSummaryLine(ctx.snapshot.round,
                                  AutoSelectModeToString(mode),
                                  totalSlots,
                                  applied.appliedOverrides,
                                  ruleHits,
                                  fallbackSlots,
                                  elapsedMs));

    for (const PlannedSlotAction& act : plan.actions) {
        if (act.kind == ActionKind::Native) {
            continue;
        }
        DecisionLogFields fields{};
        fields.round = ctx.snapshot.round;
        fields.mode = AutoSelectModeToString(mode);
        fields.slotId = act.mySlotId;
        fields.personalityId = act.ownerPersonalityId;
        fields.action = ActionKindToString(act.kind);
        fields.skillId = act.chosenSkillId;
        fields.targetSlotId = act.targetEnemySlotId;
        fields.pWin = (act.kind == ActionKind::Clash || act.tier == DecisionTier::GlobalRepair) ? act.winRate : -1.0;
        fields.ruleId = act.ruleId.empty() ? nullptr : act.ruleId.c_str();
        fields.reason = act.reason.empty() ? nullptr : act.reason.c_str();
        LogInfo("decision", FormatDecisionLine(fields));
    }
    SetBridgeBreadcrumb("idle", ctx.snapshot.round, AutoSelectModeToString(mode));
    } catch (const std::exception& ex) {
        ReportBridgeCaughtException("dispatch_exception", ex.what());
        GetGlobalToggleBus().SetLastStatus(u8"选招异常已隔离 · 已回退原版");
        if (!nativeCalled) {
            originalFn(autoTargetMgr, unusedRdx);
        }
    } catch (...) {
        ReportBridgeCaughtException("dispatch_exception", "unknown C++ exception in DispatchAutoSelect");
        GetGlobalToggleBus().SetLastStatus(u8"选招异常已隔离 · 已回退原版");
        if (!nativeCalled) {
            originalFn(autoTargetMgr, unusedRdx);
        }
    }
}

// Identical ABI signature `void(void* autoTargetManager, void* methodInfo)` — mode is
// strictly distinguished by which hook stub was entered (NEVER inspect rdx!).
void __fastcall DetourSelectByWinRate(void* autoTargetMgr, void* unusedRdx) {
    DispatchAutoSelect(autoTargetMgr, unusedRdx, AutoSelectMode::WinRate, g_hookWinRate.Original<AutoSelectFn>());
}

void __fastcall DetourSelectByMaxDmg(void* autoTargetMgr, void* unusedRdx) {
    DispatchAutoSelect(autoTargetMgr, unusedRdx, AutoSelectMode::MaxDamage, g_hookMaxDmg.Original<AutoSelectFn>());
}

}  // namespace

bool InstallAutoSelectHooks(const GameBindings& bindings) {
    std::lock_guard<std::mutex> lock(g_hookMutex);

    if (g_hooksInstalled.load(std::memory_order_acquire)) {
        return true;
    }

    // Fail-closed: refuse to install any hooks unless self-check validated all required bindings.
    if (!bindings.requiredBindingsValid ||
        !bindings.autoSelectByWinRate.IsValid() ||
        !bindings.autoSelectByMaxDmg.IsValid()) {
        LogError("hooks", "Refusing to install P-key hooks: required bindings failed self-check.");
        return false;
    }

    if (bindings.autoSelectByWinRate.methodPointer == bindings.autoSelectByMaxDmg.methodPointer) {
        LogError("hooks", "Refusing to install P-key hooks: SelectByWinRate and SelectByMaxDmg resolved to identical address.");
        return false;
    }

    const HookStatus stWin = g_hookWinRate.Install(
        reinterpret_cast<void*>(bindings.autoSelectByWinRate.methodPointer),
        reinterpret_cast<void*>(&DetourSelectByWinRate));
    if (stWin != HookStatus::Ok) {
        LogError("hooks",
                 std::string("Failed to hook AutoTargetManager.SelectByWinRate: ") + HookStatusToString(stWin));
        return false;
    }

    const HookStatus stDmg = g_hookMaxDmg.Install(
        reinterpret_cast<void*>(bindings.autoSelectByMaxDmg.methodPointer),
        reinterpret_cast<void*>(&DetourSelectByMaxDmg));
    if (stDmg != HookStatus::Ok) {
        LogError("hooks",
                 std::string("Failed to hook AutoTargetManager.SelectByMaxDmg: ") + HookStatusToString(stDmg) +
                     " — rolling back SelectByWinRate hook (fail-closed).");
        g_hookWinRate.Uninstall();
        return false;
    }

    g_hooksInstalled.store(true, std::memory_order_release);
    LogInfo("hooks", "Installed both P-key hooks (AutoTargetManager.SelectByWinRate + SelectByMaxDmg).");
    return true;
}

void RemoveAutoSelectHooks() {
    std::lock_guard<std::mutex> lock(g_hookMutex);

    g_hooksInstalled.store(false, std::memory_order_release);

    if (g_hookMaxDmg.IsInstalled()) {
        const HookStatus st = g_hookMaxDmg.Uninstall();
        if (st != HookStatus::Ok) {
            LogWarn("hooks", std::string("SelectByMaxDmg uninstall warning: ") + HookStatusToString(st));
        }
    }
    if (g_hookWinRate.IsInstalled()) {
        const HookStatus st = g_hookWinRate.Uninstall();
        if (st != HookStatus::Ok) {
            LogWarn("hooks", std::string("SelectByWinRate uninstall warning: ") + HookStatusToString(st));
        }
    }

    LogInfo("hooks", "Removed P-key hooks.");
}

bool AreAutoSelectHooksInstalled() noexcept {
    return g_hooksInstalled.load(std::memory_order_acquire);
}

}  // namespace smartp
