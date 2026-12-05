#pragma once

#include <cstdint>

namespace smartp {

// Installs process-level unhandled exception & C++ terminate handlers for SmartP.bridge.dll.
// Safe to call once during bootstrap; uses SetUnhandledExceptionFilter + std::set_terminate
// so expected __try/__except memory probes are NEVER falsely reported as crashes.
void InstallBridgeCrashDiagnostics(void* selfModuleHandle) noexcept;
void UninstallBridgeCrashDiagnostics() noexcept;

// Updates lightweight lock-free breadcrumbs so a crash report pinpoints the exact phase.
void SetBridgeBreadcrumb(const char* phase, int round = -1, const char* mode = nullptr, int slotId = -1) noexcept;
void EnterBridgeSection(const char* phase, int round = -1, const char* mode = nullptr, int slotId = -1) noexcept;
void LeaveBridgeSection() noexcept;

// Records a caught C++ exception inside a bridge boundary without crashing the game.
void ReportBridgeCaughtException(const char* phase, const char* detail) noexcept;

struct ScopedBridgeBreadcrumb {
    explicit ScopedBridgeBreadcrumb(const char* phase, int round = -1, const char* mode = nullptr, int slotId = -1) noexcept {
        EnterBridgeSection(phase, round, mode, slotId);
    }
    ~ScopedBridgeBreadcrumb() noexcept {
        LeaveBridgeSection();
    }
    ScopedBridgeBreadcrumb(const ScopedBridgeBreadcrumb&) = delete;
    ScopedBridgeBreadcrumb& operator=(const ScopedBridgeBreadcrumb&) = delete;
};

}  // namespace smartp
