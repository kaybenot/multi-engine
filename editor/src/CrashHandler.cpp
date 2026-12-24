#include "CrashHandler.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <format>
#include <fstream>

#include "me/core/Log.h"
#include "me/editor/Platform.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// clang-format off
#include <dbghelp.h>
// clang-format on
#else
#include <execinfo.h>
#include <unistd.h>
#endif

namespace me::editor {
namespace fs = std::filesystem;

namespace {

fs::path g_reportDir;
std::function<void()> g_emergency;
fs::path g_lastReport;
std::atomic<bool> g_quiet{false};
#ifndef _WIN32
std::atomic<bool> g_crashing{false};
#endif

std::string stamp() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

void runEmergency() {
    if (!g_emergency) return;
    try {
        g_emergency();
    } catch (...) {
    }
}

#ifdef _WIN32

const char* exceptionName(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation (invalid pointer)";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "misaligned data";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "float division by zero";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case 0xE06D7363: return "C++ exception";
        default: return "hardware exception";
    }
}

std::string moduleOf(const void* address, uintptr_t& offset) {
    HMODULE module = nullptr;
    offset = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(address), &module))
        return "?";
    wchar_t name[MAX_PATH] = {};
    GetModuleFileNameW(module, name, MAX_PATH);
    offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
    return pathToUtf8(fs::path(name).filename());
}

// Call stack of the faulting thread, with function names when the .pdb is there (Debug builds).
std::string stackText(const CONTEXT* faultContext) {
    std::string text;
    HANDLE process = GetCurrentProcess();
    static bool symbols = SymInitialize(process, nullptr, TRUE) != FALSE;
    CONTEXT ctx = faultContext ? *faultContext : CONTEXT{};
    if (!faultContext) RtlCaptureContext(&ctx);
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = ctx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 48; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
            break;
        if (!frame.AddrPC.Offset) break;
        uintptr_t offset = 0;
        std::string module = moduleOf(reinterpret_cast<const void*>(frame.AddrPC.Offset), offset);
        std::string function;
        if (symbols) {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256] = {};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = 255;
            DWORD64 displacement = 0;
            if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol)) function = symbol->Name;
            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(line);
            DWORD lineDisplacement = 0;
            if (SymGetLineFromAddr64(process, frame.AddrPC.Offset, &lineDisplacement, &line))
                function += std::format("  ({}:{})", fs::path(line.FileName).filename().string(), line.LineNumber);
        }
        text += std::format("  #{:<2} {}+0x{:x}  {}\n", i, module, offset, function);
    }
    return text;
}

fs::path writeReport(EXCEPTION_POINTERS* ep, const std::string& what) {
    std::error_code ec;
    fs::create_directories(g_reportDir, ec);
    const std::string base = "crash-" + stamp();
    const fs::path dump = g_reportDir / (base + ".dmp");
    HANDLE file = CreateFileW(dump.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), ep, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                          static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory), ep ? &info : nullptr,
                          nullptr, nullptr);
        CloseHandle(file);
    }
    const fs::path report = g_reportDir / (base + ".txt");
    std::ofstream out(report, std::ios::trunc);
    out << "Multi Engine editor - " << what << "\n";
    if (ep) {
        uintptr_t offset = 0;
        std::string module = moduleOf(ep->ExceptionRecord->ExceptionAddress, offset);
        out << std::format("{} (0x{:08x}) in {}+0x{:x}\n", exceptionName(ep->ExceptionRecord->ExceptionCode), ep->ExceptionRecord->ExceptionCode,
                           module, offset);
        if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
            out << std::format("{} address 0x{:x}\n", ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
                               ep->ExceptionRecord->ExceptionInformation[1]);
    }
    out << "\nCall stack:\n" << stackText(ep ? ep->ContextRecord : nullptr);
    out << "\nMinidump: " << pathToUtf8(dump) << " (open it in Visual Studio or WinDbg next to editor.pdb)\n";
    return report;
}

void showCrashMessage(const fs::path& report) {
    if (g_quiet) return;  // the editor in the background: the report file only
    std::wstring text = L"The Multi Engine editor crashed.\n\nA copy of the open scene with unsaved changes was kept: the editor offers to restore it at the next start.\n\nReport: " +
                        report.wstring();
    MessageBoxW(nullptr, text.c_str(), L"Multi Engine", MB_ICONERROR | MB_OK | MB_TOPMOST);
}

// True for the first thread that crashes: it writes the report. A mistake in a job often crashes several threads at the same
// moment; the others wait here, because returning would end the process with the report half written. False: the report itself
// crashed.
bool firstToCrash() {
    static std::atomic<DWORD> reporting{0};
    DWORD none = 0;
    if (reporting.compare_exchange_strong(none, GetCurrentThreadId())) return true;
    if (none == GetCurrentThreadId()) return false;
    Sleep(60 * 1000);  // (the process ends long before, unless its message box is open)
    while (!g_quiet) Sleep(1000);
    return false;
}

LONG WINAPI unhandledFilter(EXCEPTION_POINTERS* ep) {
    if (!firstToCrash()) return EXCEPTION_CONTINUE_SEARCH;
    fs::path report = writeReport(ep, "crash");
    runEmergency();
    showCrashMessage(report);
    return EXCEPTION_EXECUTE_HANDLER;  // end the process
}

void onAbort(int) {
    if (!firstToCrash()) return;
    fs::path report = writeReport(nullptr, "abort (assertion or fatal error)");
    runEmergency();
    showCrashMessage(report);
}

int faultFilter(EXCEPTION_POINTERS* ep, std::string& fault) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    // C++ exceptions go to the C++ handler outside; a debugger wants to stop right here.
    if (code == 0xE06D7363 || code == EXCEPTION_BREAKPOINT || code == EXCEPTION_SINGLE_STEP || code == EXCEPTION_STACK_OVERFLOW || IsDebuggerPresent())
        return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t offset = 0;
    std::string module = moduleOf(ep->ExceptionRecord->ExceptionAddress, offset);
    g_lastReport = writeReport(ep, "fault caught in play mode or a module");
    fault = std::format("{} in {}+0x{:x}", exceptionName(code), module, offset);
    return EXCEPTION_EXECUTE_HANDLER;
}

#else  // POSIX

void onSignal(int sig) {
    if (g_crashing.exchange(true)) return;
    std::error_code ec;
    fs::create_directories(g_reportDir, ec);
    const fs::path report = g_reportDir / ("crash-" + stamp() + ".txt");
    FILE* f = std::fopen(report.c_str(), "w");
    if (f) {
        std::fprintf(f, "Multi Engine editor - crash (signal %d)\n\nCall stack:\n", sig);
        std::fflush(f);
        void* frames[64];
        int n = backtrace(frames, 64);
        backtrace_symbols_fd(frames, n, fileno(f));
        std::fclose(f);
    }
    std::fprintf(stderr, "Multi Engine editor crashed (signal %d). Report: %s\n", sig, report.c_str());
    runEmergency();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

#endif

void onTerminate() {
#ifdef _WIN32
    if (firstToCrash()) {
        fs::path report = writeReport(nullptr, "std::terminate (an exception nobody caught)");
        runEmergency();
        showCrashMessage(report);
    }
#else
    onSignal(SIGABRT);
#endif
    std::_Exit(3);
}

}  // namespace

void setCrashMessageQuiet(bool quiet) { g_quiet = quiet; }

void installCrashHandler(const fs::path& reportDir, std::function<void()> emergency) {
    g_reportDir = reportDir;
    g_emergency = std::move(emergency);
    std::set_terminate(onTerminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(unhandledFilter);
    std::signal(SIGABRT, onAbort);
#else
    for (int sig : {SIGSEGV, SIGFPE, SIGILL, SIGBUS, SIGABRT}) std::signal(sig, onSignal);
#endif
}

bool runProtected(void (*fn)(void*), void* context, std::string& fault) {
#ifdef _WIN32
    __try {
        fn(context);
        return true;
    } __except (faultFilter(GetExceptionInformation(), fault)) {
        return false;
    }
#else
    (void)fault;
    fn(context);
    return true;
#endif
}

fs::path lastFaultReport() { return g_lastReport; }

}  // namespace me::editor
