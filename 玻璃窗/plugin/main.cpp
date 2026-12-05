#include "smartp/decider.h"
#include "smartp/overlay_ui.h"
#include "smartp/config.h"
#include "plan_wire.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <windows.h>

namespace fs = std::filesystem;

namespace smartp {
std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), result.data(), n, nullptr, nullptr);
    return result;
}
std::wstring GetLocalAppDataSmartPDir() {
    const wchar_t* base = _wgetenv(L"LOCALAPPDATA");
    if (!base) throw std::runtime_error("LOCALAPPDATA unavailable");
    return (fs::path(base) / L"SmartP").wstring();
}
}

namespace {

std::atomic<bool> g_pluginCrashing{false};
std::atomic<const char*> g_lastCommand{"startup"};
std::atomic<int> g_lastRound{-1};

const char* PluginExceptionName(DWORD code) noexcept {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "内存访问冲突 (ACCESS_VIOLATION)";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "数组越界 (ARRAY_BOUNDS_EXCEEDED)";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "非法指令 (ILLEGAL_INSTRUCTION)";
        case EXCEPTION_IN_PAGE_ERROR: return "内存页读取失败 (IN_PAGE_ERROR)";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "整数除零 (INT_DIVIDE_BY_ZERO)";
        case EXCEPTION_STACK_OVERFLOW: return "栈溢出 (STACK_OVERFLOW)";
        case 0xE06D7363u: return "未捕获 C++ 异常 (MSVC_CXX_EXCEPTION)";
        default: return "未知异常";
    }
}

void ResolveAddr(void* addr, char* outBuf, size_t outCap) noexcept {
    if (!outBuf || outCap == 0) return;
    HMODULE mod = nullptr;
    if (addr != nullptr &&
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(addr), &mod) && mod != nullptr) {
        char path[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
        const char* base = path;
        for (DWORD i = n; i > 0; --i) {
            if (path[i - 1] == '\\' || path[i - 1] == '/') { base = &path[i]; break; }
        }
        const auto off = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
        std::snprintf(outBuf, outCap, "%s+0x%llX (0x%016llX)",
                      base, static_cast<unsigned long long>(off),
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)));
        return;
    }
    std::snprintf(outBuf, outCap, "unknown (0x%016llX)",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)));
}

void WriteRaw(HANDLE h, const char* s) noexcept {
    if (h == INVALID_HANDLE_VALUE || !s) return;
    DWORD w = 0;
    WriteFile(h, s, static_cast<DWORD>(std::strlen(s)), &w, nullptr);
}

void WritePluginCrashReport(const char* kind, PEXCEPTION_POINTERS ep, const char* detail) noexcept {
    wchar_t base[MAX_PATH] = {};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 40) return;

    wchar_t dir1[MAX_PATH] = {}, dir2[MAX_PATH] = {}, path[MAX_PATH] = {};
    std::swprintf(dir1, MAX_PATH, L"%ls\\SmartP", base);
    CreateDirectoryW(dir1, nullptr);
    std::swprintf(dir2, MAX_PATH, L"%ls\\crashes", dir1);
    CreateDirectoryW(dir2, nullptr);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char fname[128] = {};
    std::snprintf(fname, sizeof(fname), "plugin-%s-%04u%02u%02u-%02u%02u%02u.txt",
                  kind, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::swprintf(path, MAX_PATH, L"%ls\\plugin-%hs-%04u%02u%02u-%02u%02u%02u.txt",
                  dir2, kind, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    char line[512] = {};
    char faultLoc[256] = "n/a";
    DWORD code = 0;

    if (h != INVALID_HANDLE_VALUE) {
        WriteRaw(h, "=== 玻璃窗·智能P键 插件闪退诊断报告 ===\r\n");
        std::snprintf(line, sizeof(line), "时间(本地): %04u-%02u-%02u %02u:%02u:%02u.%03u\r\n",
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        WriteRaw(h, line);
        std::snprintf(line, sizeof(line), "进程 PID: %lu   线程 TID: %lu\r\n",
                      static_cast<unsigned long>(GetCurrentProcessId()),
                      static_cast<unsigned long>(GetCurrentThreadId()));
        WriteRaw(h, line);
        std::snprintf(line, sizeof(line), "最近阶段: %s | 最近回合: %d\r\n",
                      g_lastCommand.load(std::memory_order_acquire),
                      g_lastRound.load(std::memory_order_acquire));
        WriteRaw(h, line);
        if (detail && detail[0]) {
            std::snprintf(line, sizeof(line), "异常详情: %s\r\n", detail);
            WriteRaw(h, line);
        }
        if (ep && ep->ExceptionRecord) {
            code = ep->ExceptionRecord->ExceptionCode;
            ResolveAddr(ep->ExceptionRecord->ExceptionAddress, faultLoc, sizeof(faultLoc));
            std::snprintf(line, sizeof(line), "异常代码: 0x%08lX %s\r\n异常地址: %s\r\n",
                          static_cast<unsigned long>(code), PluginExceptionName(code), faultLoc);
            WriteRaw(h, line);
            if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
                std::snprintf(line, sizeof(line), "访问详情: op=%llu addr=0x%016llX\r\n",
                              static_cast<unsigned long long>(ep->ExceptionRecord->ExceptionInformation[0]),
                              static_cast<unsigned long long>(ep->ExceptionRecord->ExceptionInformation[1]));
                WriteRaw(h, line);
            }
#if defined(_M_X64) || defined(__x86_64__)
            if (ep->ContextRecord) {
                const CONTEXT* c = ep->ContextRecord;
                std::snprintf(line, sizeof(line),
                              "寄存器: RIP=0x%016llX RSP=0x%016llX RBP=0x%016llX RAX=0x%016llX RCX=0x%016llX\r\n",
                              static_cast<unsigned long long>(c->Rip),
                              static_cast<unsigned long long>(c->Rsp),
                              static_cast<unsigned long long>(c->Rbp),
                              static_cast<unsigned long long>(c->Rax),
                              static_cast<unsigned long long>(c->Rcx));
                WriteRaw(h, line);
            }
#endif
        }
        WriteRaw(h, "\r\n--- 调用栈回溯 ---\r\n");
        void* frames[32] = {};
        const USHORT n = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
        for (USHORT i = 0; i < n; ++i) {
            char loc[256] = {};
            ResolveAddr(frames[i], loc, sizeof(loc));
            std::snprintf(line, sizeof(line), "  #%02u %s\r\n", static_cast<unsigned>(i), loc);
            WriteRaw(h, line);
        }
        CloseHandle(h);
    }

    // Notify host process over stderr immediately.
    std::fprintf(stderr, "CRASH\t%s\tcode=0x%08lX addr=%s phase=%s%s%s\n",
                 fname,
                 static_cast<unsigned long>(code),
                 faultLoc,
                 g_lastCommand.load(std::memory_order_acquire),
                 (detail && detail[0]) ? " detail=" : "",
                 (detail && detail[0]) ? detail : "");
    std::fflush(stderr);
}

LONG WINAPI PluginUnhandledFilter(PEXCEPTION_POINTERS ep) {
    if (!g_pluginCrashing.exchange(true, std::memory_order_acq_rel)) {
        WritePluginCrashReport("crash", ep, nullptr);
        g_pluginCrashing.store(false, std::memory_order_release);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

void PluginTerminateHandler() {
    if (!g_pluginCrashing.exchange(true, std::memory_order_acq_rel)) {
        std::string msg = "std::terminate";
        try {
            if (auto eptr = std::current_exception()) std::rethrow_exception(eptr);
        } catch (const std::exception& e) {
            msg = e.what();
        } catch (...) {
            msg = "unknown C++ exception";
        }
        WritePluginCrashReport("terminate", nullptr, msg.c_str());
        g_pluginCrashing.store(false, std::memory_order_release);
    }
    std::abort();
}

void InstallPluginCrashDiagnostics() noexcept {
    SetUnhandledExceptionFilter(&PluginUnhandledFilter);
    std::set_terminate(&PluginTerminateHandler);
}

}  // namespace

static void ExitHost() { std::cerr << "HOST_EXIT" << std::endl; }

static void SyncAutoPressFlag(bool enabled) {
    try {
        std::error_code ec;
        const auto dir = fs::path(smartp::GetLocalAppDataSmartPDir());
        const auto flag = dir / L"auto-press.flag";
        if (enabled) {
            fs::create_directories(dir, ec);
            std::ofstream out(flag, std::ios::binary | std::ios::trunc);
        } else {
            fs::remove(flag, ec);
        }
    } catch (...) {
    }
}

int main(int argc, char** argv) {
    using namespace smartp;
    InstallPluginCrashDiagnostics();
    g_lastCommand.store("init", std::memory_order_release);

    if (argc != 2 || std::string(argv[1]) != "--plugin") return 2;
    try {
        ToggleBus bus;
        bus.InitFromRegistry();
        size_t count = 0;
        const auto* metas = GetBuiltinRuleMetas(count);
        const wchar_t* profile = _wgetenv(L"SMARTP_PLUGIN_DATA");
        const auto path = profile ? (fs::path(profile) / L"toggles.ini").wstring() : ToggleStore::DefaultPath();
        fs::create_directories(fs::path(path).parent_path());
        auto initial = bus.GetSnapshot();
        bool found = false;
        if (!ToggleStore::Load(initial, metas, count, path, &found)) return 2;
        if (!found && path != ToggleStore::DefaultPath()) {
            ToggleStore::Load(initial, metas, count, ToggleStore::DefaultPath());
        }
        bus.ApplyState(initial, false);
        SyncAutoPressFlag(initial.autoPressP);
        bus.AddChangeCallback([&](const ToggleState& state) {
            ToggleStore::Save(state, metas, count, path);
            SyncAutoPressFlag(state.autoPressP);
        });
        bus.SetRuntimeFlags(true, true, false);
        OverlayUi ui;
        g_lastCommand.store("overlay_start", std::memory_order_release);
        if (!ui.Start(&bus, nullptr, ExitHost, false)) {
            WritePluginCrashReport("startup_fail", nullptr, "Direct2D 作战指令浮层初始化失败（可能显卡驱动或系统组件异常）");
            return 3;
        }
        g_lastCommand.store("ready", std::memory_order_release);
        std::cout << "READY\t1" << std::endl;
        for (std::string line; std::getline(std::cin, line);) {
            // The Framework process launcher can prefix the first UTF-8 command with a BOM.
            if (line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);
            if (line == "STOP") break;
            try {
                if (line == "SETTINGS") {
                    g_lastCommand.store("SETTINGS", std::memory_order_release);
                    const bool ok = ui.IsRunning() || ui.Start(&bus, nullptr, ExitHost);
                    if (ok) ui.SetVisible(true);
                    std::cout << (ok ? "OK" : "ERROR\tSettings") << std::endl;
                } else if (line == "HIDE_SETTINGS" || line == "TOGGLE_SETTINGS" || line == "COLLAPSE" || line == "EXPAND") {
                    g_lastCommand.store("UI_CMD", std::memory_order_release);
                    if (line == "HIDE_SETTINGS") ui.SetVisible(false);
                    else if (line == "TOGGLE_SETTINGS") ui.ToggleVisible();
                    else ui.SetCollapsed(line == "COLLAPSE");
                    std::cout << "OK" << std::endl;
                } else if (line == "IS_VISIBLE" || line == "IS_COLLAPSED") {
                    const bool value = line == "IS_VISIBLE" ? ui.IsVisible() : ui.IsCollapsed();
                    std::cout << (value ? "OK" : "NO") << std::endl;
                } else if (line == "IDLE") {
                    g_lastCommand.store("IDLE", std::memory_order_release);
                    bus.SetRuntimeFlags(true, true, false);
                    std::cout << "OK" << std::endl;
                } else if (line.rfind("TURN\t", 0) == 0) {
                    g_lastCommand.store("TURN_PARSE", std::memory_order_release);
                    const auto sep = line.find('\t', 5);
                    Snapshot snap;
                    if (sep == std::string::npos || (line.substr(5, sep - 5) != "win" && line.substr(5, sep - 5) != "damage") ||
                        !DeserializeSnapshotJson(line.substr(sep + 1), snap)) {
                        std::cout << "ERROR\tSnapshot" << std::endl;
                        continue;
                    }
                    g_lastRound.store(snap.round, std::memory_order_release);
                    const auto mode = line.substr(5, sep - 5) == "damage" ? AutoSelectMode::MaxDamage : AutoSelectMode::WinRate;
                    if (fs::exists(fs::path(GetLocalAppDataSmartPDir()) / L"dump-turns.flag")) {
                        std::error_code ec;
                        const auto dir = fs::path(GetLocalAppDataSmartPDir()) / L"turns";
                        fs::create_directories(dir, ec);
                        SYSTEMTIME st{};
                        GetLocalTime(&st);
                        wchar_t name[64]{};
                        swprintf_s(name, L"%04d%02d%02d-%02d%02d%02d-%s.json", st.wYear, st.wMonth, st.wDay,
                                   st.wHour, st.wMinute, st.wSecond, mode == AutoSelectMode::MaxDamage ? L"dmg" : L"win");
                        std::ofstream out(dir / name, std::ios::binary);
                        out << line.substr(sep + 1);
                    }
                    g_lastCommand.store("TURN_DECIDE", std::memory_order_release);
                    auto state = bus.GetSnapshot(), degraded = state;
                    const auto plan = DecideTurn(snap, state, mode, &degraded);
                    for (size_t i = 0; i < count; ++i) bus.SetDegraded(i, degraded.degraded[i], degraded.degradedReason[i]);
                    auto stats = bus.GetStats();
                    stats.inBattle = !snap.mySlots.empty();
                    ++stats.resolvedCount;
                    stats.ruleHitCount += plan.ruleHitCount;
                    stats.overrideCount += plan.OverrideCount();
                    bus.UpdateStats(stats);
                    std::cout << "PLAN\t" << wire::EncodePlan(plan) << std::endl;
                    g_lastCommand.store("ready", std::memory_order_release);
                } else {
                    std::cout << "ERROR\tUnknown request" << std::endl;
                }
            } catch (const std::exception& ex) {
                WritePluginCrashReport("caught", nullptr, ex.what());
                if (line.rfind("TURN\t", 0) == 0) std::cout << "NATIVE" << std::endl;
                else std::cout << "ERROR\tException" << std::endl;
            } catch (...) {
                WritePluginCrashReport("caught", nullptr, "unknown C++ exception in command loop");
                if (line.rfind("TURN\t", 0) == 0) std::cout << "NATIVE" << std::endl;
                else std::cout << "ERROR\tException" << std::endl;
            }
        }
        ui.Stop();
        return 0;
    } catch (const std::exception& ex) {
        WritePluginCrashReport("fatal", nullptr, ex.what());
        return 4;
    } catch (...) {
        WritePluginCrashReport("fatal", nullptr, "unknown fatal C++ exception");
        return 4;
    }
}
