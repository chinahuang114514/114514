#include "smartp/crash_diag.h"

#include "smartp/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

namespace smartp {
namespace {

std::atomic<HMODULE> g_selfModule{nullptr};
std::atomic<uintptr_t> g_selfBase{0};
std::atomic<uintptr_t> g_selfEnd{0};
std::atomic<bool> g_installed{false};
std::atomic<bool> g_writingCrash{false};

LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
std::terminate_handler g_prevTerminate = nullptr;

// Lock-free global breadcrumb (last active bridge operation across threads).
std::atomic<const char*> g_lastPhase{"idle"};
std::atomic<const char*> g_lastMode{"none"};
std::atomic<int> g_lastRound{-1};
std::atomic<int> g_lastSlot{-1};
std::atomic<DWORD> g_lastTid{0};

thread_local int t_bridgeDepth = 0;
thread_local const char* t_threadPhase = "idle";

// Minimal MiniDumpWriteDump typedef so we have ZERO static dependency on dbghelp.dll.
struct MiniDumpExceptionInfo {
    DWORD ThreadId;
    PEXCEPTION_POINTERS ExceptionPointers;
    BOOL ClientPointers;
};

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE hProcess,
                                          DWORD ProcessId,
                                          HANDLE hFile,
                                          DWORD DumpType,
                                          MiniDumpExceptionInfo* ExceptionParam,
                                          void* UserStreamParam,
                                          void* CallbackParam);

const char* ExceptionCodeName(DWORD code) noexcept {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "内存访问冲突 (ACCESS_VIOLATION)";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "数组越界 (ARRAY_BOUNDS_EXCEEDED)";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "数据对齐异常 (DATATYPE_MISALIGNMENT)";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "浮点除零 (FLT_DIVIDE_BY_ZERO)";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "非法指令 (ILLEGAL_INSTRUCTION)";
        case EXCEPTION_IN_PAGE_ERROR: return "内存页读取失败 (IN_PAGE_ERROR)";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "整数除零 (INT_DIVIDE_BY_ZERO)";
        case EXCEPTION_PRIV_INSTRUCTION: return "特权指令异常 (PRIV_INSTRUCTION)";
        case EXCEPTION_STACK_OVERFLOW: return "栈溢出 (STACK_OVERFLOW)";
        case 0xE06D7363u: return "未捕获 C++ 异常 (MSVC_CXX_EXCEPTION)";
        case 0xE0434352u: return "未捕获托管异常 (CLR_EXCEPTION)";
        default: return "未知异常";
    }
}

bool IsAddrInSelfModule(uintptr_t addr) noexcept {
    const uintptr_t base = g_selfBase.load(std::memory_order_acquire);
    const uintptr_t end = g_selfEnd.load(std::memory_order_acquire);
    return base != 0 && addr >= base && addr < end;
}

void ResolveModuleOffset(void* addr, char* outBuf, size_t outCap) noexcept {
    if (outBuf == nullptr || outCap == 0) return;
    outBuf[0] = '\0';
    if (addr == nullptr) {
        std::snprintf(outBuf, outCap, "0x0000000000000000");
        return;
    }
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(addr),
                           &mod) &&
        mod != nullptr) {
        char path[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
        const char* baseName = path;
        if (n > 0) {
            for (DWORD i = n; i > 0; --i) {
                if (path[i - 1] == '\\' || path[i - 1] == '/') {
                    baseName = &path[i];
                    break;
                }
            }
        } else {
            baseName = "unknown";
        }
        const uintptr_t offset = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
        std::snprintf(outBuf, outCap, "%s+0x%llX (0x%016llX)",
                      baseName,
                      static_cast<unsigned long long>(offset),
                      static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)));
        return;
    }
    std::snprintf(outBuf, outCap, "unknown (0x%016llX)",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)));
}

bool BuildCrashDir(wchar_t* outDir, size_t cap) noexcept {
    wchar_t base[MAX_PATH] = {};
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 32) return false;

    wchar_t smartpDir[MAX_PATH] = {};
    std::swprintf(smartpDir, MAX_PATH, L"%ls\\SmartP", base);
    CreateDirectoryW(smartpDir, nullptr);

    std::swprintf(outDir, cap, L"%ls\\crashes", smartpDir);
    CreateDirectoryW(outDir, nullptr);
    return true;
}

void WriteRawUtf8(HANDLE h, const char* s) noexcept {
    if (h == INVALID_HANDLE_VALUE || s == nullptr) return;
    DWORD written = 0;
    WriteFile(h, s, static_cast<DWORD>(std::strlen(s)), &written, nullptr);
}

void TryWriteMiniDump(const wchar_t* dmpPath, PEXCEPTION_POINTERS ep) noexcept {
    if (dmpPath == nullptr || ep == nullptr) return;
    HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
    if (dbghelp == nullptr) return;
    auto fn = reinterpret_cast<MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (fn != nullptr) {
        HANDLE hDump = CreateFileW(dmpPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hDump != INVALID_HANDLE_VALUE) {
            MiniDumpExceptionInfo info{};
            info.ThreadId = GetCurrentThreadId();
            info.ExceptionPointers = ep;
            info.ClientPointers = FALSE;
            // 0 = MiniDumpNormal (small, fast, contains threads + stacks + module list).
            fn(GetCurrentProcess(), GetCurrentProcessId(), hDump, 0, &info, nullptr, nullptr);
            CloseHandle(hDump);
        }
    }
    FreeLibrary(dbghelp);
}

void WriteCrashReport(const char* kind,
                      PEXCEPTION_POINTERS ep,
                      const char* extraDetail,
                      bool writeDump) noexcept {
    wchar_t crashDir[MAX_PATH] = {};
    if (!BuildCrashDir(crashDir, MAX_PATH)) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t txtPath[MAX_PATH] = {};
    wchar_t dmpPath[MAX_PATH] = {};
    char fileNameUtf8[128] = {};
    std::snprintf(fileNameUtf8, sizeof(fileNameUtf8),
                  "bridge-%s-%04u%02u%02u-%02u%02u%02u.txt",
                  kind, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::swprintf(txtPath, MAX_PATH, L"%ls\\bridge-%hs-%04u%02u%02u-%02u%02u%02u.txt",
                  crashDir, kind, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::swprintf(dmpPath, MAX_PATH, L"%ls\\bridge-%hs-%04u%02u%02u-%02u%02u%02u.dmp",
                  crashDir, kind, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    HANDLE h = CreateFileW(txtPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    char line[512] = {};
    WriteRawUtf8(h, "=== 玻璃窗游戏桥接 闪退诊断报告 ===\r\n");
    std::snprintf(line, sizeof(line), "时间(本地): %04u-%02u-%02u %02u:%02u:%02u.%03u\r\n",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    WriteRawUtf8(h, line);

    std::snprintf(line, sizeof(line), "进程 PID: %lu   崩溃线程 TID: %lu\r\n",
                  static_cast<unsigned long>(GetCurrentProcessId()),
                  static_cast<unsigned long>(GetCurrentThreadId()));
    WriteRawUtf8(h, line);

    std::snprintf(line, sizeof(line), "桥接模块范围: 0x%016llX - 0x%016llX\r\n",
                  static_cast<unsigned long long>(g_selfBase.load(std::memory_order_acquire)),
                  static_cast<unsigned long long>(g_selfEnd.load(std::memory_order_acquire)));
    WriteRawUtf8(h, line);

    const char* lastPhase = g_lastPhase.load(std::memory_order_acquire);
    const char* lastMode = g_lastMode.load(std::memory_order_acquire);
    std::snprintf(line, sizeof(line),
                  "最近桥接阶段: %s | 回合=%d | 模式=%s | 槽位=%d | 最近线程=%lu | 崩溃线程在桥接内=%s(%s)\r\n",
                  lastPhase ? lastPhase : "unknown",
                  g_lastRound.load(std::memory_order_acquire),
                  lastMode ? lastMode : "none",
                  g_lastSlot.load(std::memory_order_acquire),
                  static_cast<unsigned long>(g_lastTid.load(std::memory_order_acquire)),
                  t_bridgeDepth > 0 ? "是" : "否",
                  t_threadPhase ? t_threadPhase : "idle");
    WriteRawUtf8(h, line);

    if (extraDetail != nullptr && extraDetail[0] != '\0') {
        std::snprintf(line, sizeof(line), "附加说明: %s\r\n", extraDetail);
        WriteRawUtf8(h, line);
    }

    char faultLoc[256] = "n/a";
    bool involvesBridge = (t_bridgeDepth > 0);
    DWORD excCode = 0;

    if (ep != nullptr && ep->ExceptionRecord != nullptr) {
        const EXCEPTION_RECORD* er = ep->ExceptionRecord;
        excCode = er->ExceptionCode;
        ResolveModuleOffset(er->ExceptionAddress, faultLoc, sizeof(faultLoc));
        if (IsAddrInSelfModule(reinterpret_cast<uintptr_t>(er->ExceptionAddress))) {
            involvesBridge = true;
        }
        std::snprintf(line, sizeof(line), "异常代码: 0x%08lX %s\r\n",
                      static_cast<unsigned long>(excCode), ExceptionCodeName(excCode));
        WriteRawUtf8(h, line);
        std::snprintf(line, sizeof(line), "异常地址: %s\r\n", faultLoc);
        WriteRawUtf8(h, line);

        if (excCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
            const char* op = er->ExceptionInformation[0] == 0 ? "读取" :
                             er->ExceptionInformation[0] == 1 ? "写入" :
                             er->ExceptionInformation[0] == 8 ? "执行" : "访问";
            std::snprintf(line, sizeof(line), "访问详情: 尝试%s无效地址 0x%016llX\r\n",
                          op, static_cast<unsigned long long>(er->ExceptionInformation[1]));
            WriteRawUtf8(h, line);
        }

#if defined(_M_X64) || defined(__x86_64__)
        if (ep->ContextRecord != nullptr) {
            const CONTEXT* c = ep->ContextRecord;
            WriteRawUtf8(h, "\r\n--- x64 寄存器 ---\r\n");
            std::snprintf(line, sizeof(line),
                          "RIP=0x%016llX  RSP=0x%016llX  RBP=0x%016llX  EFL=0x%08lX\r\n",
                          static_cast<unsigned long long>(c->Rip),
                          static_cast<unsigned long long>(c->Rsp),
                          static_cast<unsigned long long>(c->Rbp),
                          static_cast<unsigned long>(c->EFlags));
            WriteRawUtf8(h, line);
            std::snprintf(line, sizeof(line),
                          "RAX=0x%016llX  RBX=0x%016llX  RCX=0x%016llX  RDX=0x%016llX\r\n",
                          static_cast<unsigned long long>(c->Rax),
                          static_cast<unsigned long long>(c->Rbx),
                          static_cast<unsigned long long>(c->Rcx),
                          static_cast<unsigned long long>(c->Rdx));
            WriteRawUtf8(h, line);
            std::snprintf(line, sizeof(line),
                          "RSI=0x%016llX  RDI=0x%016llX  R8 =0x%016llX  R9 =0x%016llX\r\n",
                          static_cast<unsigned long long>(c->Rsi),
                          static_cast<unsigned long long>(c->Rdi),
                          static_cast<unsigned long long>(c->R8),
                          static_cast<unsigned long long>(c->R9));
            WriteRawUtf8(h, line);
        }
#endif
    }

    WriteRawUtf8(h, "\r\n--- 调用栈回溯 ---\r\n");
    void* frames[32] = {};
    const USHORT captured = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    for (USHORT i = 0; i < captured; ++i) {
        if (IsAddrInSelfModule(reinterpret_cast<uintptr_t>(frames[i]))) {
            involvesBridge = true;
        }
        char loc[256] = {};
        ResolveModuleOffset(frames[i], loc, sizeof(loc));
        std::snprintf(line, sizeof(line), "  #%02u %s\r\n", static_cast<unsigned>(i), loc);
        WriteRawUtf8(h, line);
    }

    std::snprintf(line, sizeof(line), "\r\n归属判断: %s\r\n",
                  involvesBridge ? "调用栈或故障点涉及 SmartP 桥接模块" : "故障点与调用栈未直接命中 SmartP 桥接模块（可能为游戏本体或其他模块）");
    WriteRawUtf8(h, line);

    CloseHandle(h);

    if (writeDump && involvesBridge && ep != nullptr) {
        TryWriteMiniDump(dmpPath, ep);
    }

    // Best-effort single line into smartp.log so EventLogWindow highlights it immediately.
    std::snprintf(line, sizeof(line),
                  "检测到游戏进程崩溃(%s) code=0x%08lX addr=%s phase=%s report=%s",
                  involvesBridge ? "涉及桥接" : "外部/游戏模块",
                  static_cast<unsigned long>(excCode),
                  faultLoc,
                  lastPhase ? lastPhase : "idle",
                  fileNameUtf8);
    LogError("crash", line);
    Logger::Global().Flush();
}

LONG WINAPI BridgeUnhandledExceptionFilter(PEXCEPTION_POINTERS ep) {
    if (!g_writingCrash.exchange(true, std::memory_order_acq_rel)) {
        WriteCrashReport("crash", ep, nullptr, true);
        g_writingCrash.store(false, std::memory_order_release);
    }
    if (g_prevFilter != nullptr && g_prevFilter != &BridgeUnhandledExceptionFilter) {
        return g_prevFilter(ep);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void BridgeTerminateHandler() {
    if (!g_writingCrash.exchange(true, std::memory_order_acq_rel)) {
        std::string detail = "std::terminate triggered";
        try {
            if (auto eptr = std::current_exception()) {
                std::rethrow_exception(eptr);
            }
        } catch (const std::exception& e) {
            detail = std::string("未捕获 C++ 异常: ") + e.what();
        } catch (...) {
            detail = "未捕获未知 C++ 异常";
        }
        WriteCrashReport("terminate", nullptr, detail.c_str(), false);
        g_writingCrash.store(false, std::memory_order_release);
    }
    if (g_prevTerminate != nullptr && g_prevTerminate != &BridgeTerminateHandler) {
        g_prevTerminate();
    }
    std::abort();
}

}  // namespace

void InstallBridgeCrashDiagnostics(void* selfModuleHandle) noexcept {
    if (g_installed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    HMODULE mod = reinterpret_cast<HMODULE>(selfModuleHandle);
    if (mod == nullptr) {
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&InstallBridgeCrashDiagnostics),
                           &mod);
    }
    g_selfModule.store(mod, std::memory_order_release);
    if (mod != nullptr) {
        const auto base = reinterpret_cast<uintptr_t>(mod);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
                g_selfBase.store(base, std::memory_order_release);
                g_selfEnd.store(base + nt->OptionalHeader.SizeOfImage, std::memory_order_release);
            }
        }
    }
    g_prevFilter = SetUnhandledExceptionFilter(&BridgeUnhandledExceptionFilter);
    g_prevTerminate = std::set_terminate(&BridgeTerminateHandler);
}

void UninstallBridgeCrashDiagnostics() noexcept {
    if (!g_installed.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (g_prevFilter != nullptr) {
        SetUnhandledExceptionFilter(g_prevFilter);
        g_prevFilter = nullptr;
    }
    if (g_prevTerminate != nullptr) {
        std::set_terminate(g_prevTerminate);
        g_prevTerminate = nullptr;
    }
}

void SetBridgeBreadcrumb(const char* phase, int round, const char* mode, int slotId) noexcept {
    if (phase != nullptr) g_lastPhase.store(phase, std::memory_order_release);
    if (round >= 0) g_lastRound.store(round, std::memory_order_release);
    if (mode != nullptr) g_lastMode.store(mode, std::memory_order_release);
    if (slotId >= 0) g_lastSlot.store(slotId, std::memory_order_release);
    g_lastTid.store(GetCurrentThreadId(), std::memory_order_release);
}

void EnterBridgeSection(const char* phase, int round, const char* mode, int slotId) noexcept {
    ++t_bridgeDepth;
    if (phase != nullptr) t_threadPhase = phase;
    SetBridgeBreadcrumb(phase, round, mode, slotId);
}

void LeaveBridgeSection() noexcept {
    if (t_bridgeDepth > 0) --t_bridgeDepth;
    if (t_bridgeDepth == 0) t_threadPhase = "idle";
}

void ReportBridgeCaughtException(const char* phase, const char* detail) noexcept {
    if (!g_writingCrash.exchange(true, std::memory_order_acq_rel)) {
        SetBridgeBreadcrumb(phase ? phase : "caught_exception");
        WriteCrashReport("caught", nullptr, detail ? detail : "caught C++ exception", false);
        g_writingCrash.store(false, std::memory_order_release);
    }
}

}  // namespace smartp
