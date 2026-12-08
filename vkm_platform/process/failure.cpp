#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/failure.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string_view>
#include <system_error>

#if !defined(_WIN32)
    #include <climits>
    #include <ctime>
    #include <dlfcn.h>
    #include <execinfo.h>
    #include <fcntl.h>
    #include <link.h>
    #include <poll.h>
    #include <sys/syscall.h>
    #include <ucontext.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"
#include "vkm_log/log_file.h"
#include "vkm_log/logger.h"

#include "vkm_platform/detail/crash_stack.h"
#include "vkm_platform/windows_api.h"

// dbghelp.h needs the Windows headers first.
#if defined(_WIN32)
    #include <dbghelp.h>
#endif

namespace Vkm::Platform {

namespace {

constexpr size_t MOST_FRAMES = 64;  ///< How many frames a report reads, from the top of the stack. The report says when the stack goes deeper.

#if defined(_WIN32)
using Detail::LONGEST_PATH;

using File = HANDLE;
#else
constexpr size_t LONGEST_PATH = PATH_MAX;  ///< The longest path Linux opens, with its NUL.

using File = int;
#endif

constexpr size_t LONGEST_NAME = 6 + 8 + 1 + 6 + 1 + 20 + 4;  ///< "crash-", 8 digits of date, "-", 6 digits of time, "-", up to 20 digits of process id, and ".txt" or ".dmp".

std::atomic<bool>     g_listening{false};  ///< Set after g_path and g_about are filled, and read by a handler before it reads them, so a crash on any thread finds them complete.
std::atomic<uint64_t> g_reporter{0};       ///< The system's id of the first thread to crash, which writes the report, or 0.
std::atomic<uint32_t> g_steps{0};          ///< The steps the report has taken, so that another thread sees whether it goes on: the log written out, and then each piece.

std::string_view                  g_about;               ///< What every report begins with. Its text is never freed, because a crash may come while the process ends.
std::filesystem::path::value_type g_path[LONGEST_PATH];  ///< The path of the file being written: the folder, then each file's name.
size_t                            g_folderEnd = 0;       ///< Where the folder ends in g_path, or 0 when there is none.

struct Stamp {
    int year   = 0;
    int month  = 0;
    int day    = 0;
    int hour   = 0;
    int minute = 0;
    int second = 0;
};

struct Number {
    char   digits[20] = {};              ///< As many as a uint64_t has at most, filled from the end.
    size_t first      = sizeof(digits);  ///< Where the number begins in them.

    std::string_view view() const { return {digits + first, sizeof(digits) - first}; }
};

Number inBase(uint64_t base, uint64_t value, size_t atLeast) {
    Number number;
    do {
        number.digits[--number.first] = "0123456789abcdef"[value % base];
        value /= base;
    } while (value != 0 || number.view().size() < atLeast);
    return number;
}

bool namePath(const Stamp& at, uint64_t pid, std::string_view extension) {
    if (g_folderEnd == 0) return false;
    size_t end = g_folderEnd;
    const auto add = [&end](std::string_view text) {
        for (const char c : text) {
            if (end < LONGEST_PATH) g_path[end++] = static_cast<std::filesystem::path::value_type>(c);
        }
    };
    const auto addNumber = [&add](uint64_t value, size_t atLeast) { add(inBase(10, value, atLeast).view()); };

    g_path[end++] = std::filesystem::path::preferred_separator;
    add("crash-");
    addNumber(static_cast<uint64_t>(at.year), 4);
    addNumber(static_cast<uint64_t>(at.month), 2);
    addNumber(static_cast<uint64_t>(at.day), 2);
    add("-");
    addNumber(static_cast<uint64_t>(at.hour), 2);
    addNumber(static_cast<uint64_t>(at.minute), 2);
    addNumber(static_cast<uint64_t>(at.second), 2);
    add("-");
    addNumber(pid, 1);
    add(extension);
    if (end == LONGEST_PATH) return false;
    g_path[end] = 0;
    return true;
}

void writeAll(File file, std::string_view text);

// Each piece is written as it is made, so a report has no length to fit in, and a crash inside it leaves every piece before.
void say(File file, std::string_view text) {
    writeAll(file, text);
    ++g_steps;
}

void sayNumber(File file, uint64_t value) { say(file, inBase(10, value, 1).view()); }

void sayHex(File file, uint64_t value, size_t atLeast = 16) {
    say(file, "0x");
    say(file, inBase(16, value, atLeast).view());
}

void sayHeading(File file, std::string_view what, const uintptr_t* reached, bool flushed) {
    say(file, g_about);
    say(file, "Crashed: ");
    say(file, what);
    if (reached) {
        say(file, ", at memory ");
        sayHex(file, *reached);
    }
    say(file, "\n");
    if (!flushed) say(file, "The log's last lines may be missing: they were not all written out before the crash's own.\n");
}

void sayFrame(File file, size_t index, const void* address);

void sayStrayCall(File file, const void* top, const void* returnTo) {
    sayFrame(file, 0, top);
    sayFrame(file, 1, static_cast<const char*>(returnTo) - 1);
    say(file, "It jumped where no code is: #1 is the return address on the stack, its caller's for a call, and the frames below it are not read.\n");
}

void sayStack(File file, void* const* frames, size_t count, const void* top) {
    // The handler's own frames are at the top. Start at the frame where the crash stopped, if it is in the list.
    size_t first = 0;
    while (first < count && frames[first] != top) ++first;
    const bool found = first < count;
    size_t     index = 0;
    if (!found) {
        first = 0;
        if (top) sayFrame(file, index++, top);
    }
    for (size_t i = first; i < count; ++i) {
        // Every frame below the top is a return address. Subtracting one gives an address inside the call itself.
        const auto* frame = static_cast<const char*>(frames[i]);
        sayFrame(file, index++, found && i == first ? frame : frame - 1);
    }
    if (count < MOST_FRAMES) return;
    say(file, "The stack goes on below: a report reads its top ");
    sayNumber(file, MOST_FRAMES);
    say(file, " frames.\n");
}

bool flushLog() {
    const bool flushed = Log::flushAtCrash();
    ++g_steps;
    return flushed;
}

uint64_t threadId();

void rest(std::chrono::milliseconds span);

void waitForReport() {
    // A step writes less than the log does, so one that takes longer than the log waits is stuck, maybe on a lock that this thread's crash holds. The log's own wait ends by itself.
    uint32_t before = 0;
    do {
        before = g_steps.load();
        rest(Log::CRASH_WAIT);
    } while (before == 0 || g_steps.load() != before);
}

bool takeReportOrWait() {
    const uint64_t self = threadId();
    uint64_t reporter   = 0;
    if (g_reporter.compare_exchange_strong(reporter, self)) return true;
    // A crash inside the report comes back here on the reporting thread, which then writes no second report.
    if (reporter != self) waitForReport();
    return false;
}

#if !defined(_WIN32)

constexpr int CRASHES[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

struct sigaction g_before[std::size(CRASHES)] = {};  ///< What handled each signal of CRASHES before this handler.

std::string_view signalName(int signal) {
    switch (signal) {
        case SIGSEGV: return "SIGSEGV (memory it may not reach)";
        case SIGBUS:  return "SIGBUS (memory it may not reach)";
        case SIGFPE:  return "SIGFPE (an arithmetic fault)";
        case SIGILL:  return "SIGILL (an illegal instruction)";
        case SIGABRT: return "SIGABRT (aborted, as a failed check or an uncaught exception does)";
        default:      return "a signal";
    }
}

const void* stoppedAt(const void* context) {
    const auto* stopped = static_cast<const ucontext_t*>(context);
#if defined(__x86_64__)
    return reinterpret_cast<const void*>(stopped->uc_mcontext.gregs[REG_RIP]);
#elif defined(__aarch64__)
    return reinterpret_cast<const void*>(stopped->uc_mcontext.pc);
#else
    static_cast<void>(stopped);
    return nullptr;
#endif
}

const void* returnAddress(const void* context) {
    const auto* stopped = static_cast<const ucontext_t*>(context);
#if defined(__x86_64__)
    // A call pushes the return address on the top of the stack.
    return *reinterpret_cast<void* const*>(stopped->uc_mcontext.gregs[REG_RSP]);
#elif defined(__aarch64__)
    return reinterpret_cast<const void*>(stopped->uc_mcontext.regs[30]);
#else
    static_cast<void>(stopped);
    return nullptr;
#endif
}

void sayFrame(File file, size_t index, const void* address) {
    say(file, "  #");
    sayNumber(file, index);
    say(file, " ");
    Dl_info   found{};
    link_map* module = nullptr;
    if (dladdr1(address, &found, reinterpret_cast<void**>(&module), RTLD_DL_LINKMAP) == 0 || !module) {
        sayHex(file, reinterpret_cast<uintptr_t>(address));
        say(file, " in no module\n");
        return;
    }
    // Less the module's load bias, as addr2line takes it.
    sayHex(file, reinterpret_cast<uintptr_t>(address) - module->l_addr);
    say(file, " ");
    say(file, found.dli_fname ? found.dli_fname : "?");
    if (found.dli_sname) {
        say(file, " (");
        say(file, found.dli_sname);
        say(file, "+");
        sayHex(file, reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(found.dli_saddr), 1);
        say(file, ")");
    }
    say(file, "\n");
}

Stamp utcNow() {
    // The C library's calendar may take a lock that the crash holds.
    const int64_t seconds = static_cast<int64_t>(std::time(nullptr));
    const int64_t inDay   = seconds % 86400;

    // Howard Hinnant's days-to-civil algorithm, from the days since 1970-01-01.
    const int64_t days      = seconds / 86400 + 719468;
    const int64_t era       = (days >= 0 ? days : days - 146096) / 146097;
    const int64_t ofEra     = days - era * 146097;
    const int64_t yearOf    = (ofEra - ofEra / 1460 + ofEra / 36524 - ofEra / 146096) / 365;
    const int64_t ofYear    = ofEra - (365 * yearOf + yearOf / 4 - yearOf / 100);
    const int64_t fromMarch = (5 * ofYear + 2) / 153;
    const int64_t month     = fromMarch < 10 ? fromMarch + 3 : fromMarch - 9;

    Stamp at;

    at.year   = static_cast<int>(yearOf + era * 400 + (month <= 2 ? 1 : 0));
    at.month  = static_cast<int>(month);
    at.day    = static_cast<int>(ofYear - (153 * fromMarch + 2) / 5 + 1);
    at.hour   = static_cast<int>(inDay / 3600);
    at.minute = static_cast<int>(inDay / 60 % 60);
    at.second = static_cast<int>(inDay % 60);
    return at;
}

void writeAll(File file, std::string_view text) {
    while (!text.empty()) {
        const ssize_t wrote = ::write(file, text.data(), text.size());
        if (wrote <= 0) return;
        text.remove_prefix(static_cast<size_t>(wrote));
    }
}

void writeReport(int signal, const siginfo_t* info, const void* context, bool flushed) {
    if (!namePath(utcNow(), static_cast<uint64_t>(getpid()), ".txt")) return;
    const int file = ::open(g_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (file < 0) return;

    // Only a fault from the system itself (si_code above 0) has a memory address. In a signal that a process sent, those bytes are the sender's pid and uid. SI_KERNEL has no address either; x86-64 gives it for the general-protection fault of a wild pointer.
    const bool faulted = signal == SIGSEGV || signal == SIGBUS;
    const bool fault   = faulted && info->si_code > 0 && info->si_code != SI_KERNEL;
    const uintptr_t reached = reinterpret_cast<uintptr_t>(info->si_addr);
    sayHeading(file, signalName(signal), fault ? &reached : nullptr, flushed);
    say(file, "Stack, the top first: each frame's address in its module, which addr2line -e <the module's symbols> reads\n");
    const void* top = stoppedAt(context);
    // If the fault was fetching the instruction itself, the program jumped to a place with no code. The unwinder finds no frame there and may fault when it reads it.
    const bool  jumped   = fault && signal == SIGSEGV && info->si_addr == top;
    const void* returnTo = jumped ? returnAddress(context) : nullptr;
    if (returnTo) {
        sayStrayCall(file, top, returnTo);
    } else {
        void*     frames[MOST_FRAMES];
        const int count = backtrace(frames, MOST_FRAMES);
        sayStack(file, frames, static_cast<size_t>(count), top);
    }
    ::close(file);
}

uint64_t threadId() {
    return static_cast<uint64_t>(syscall(SYS_gettid));
}

void rest(std::chrono::milliseconds span) {
    // POSIX lets a handler call poll() and read the clock. A signal can cut one wait short, hence the end.
    using Clock = std::chrono::steady_clock;
    const Clock::time_point end = Clock::now() + span;
    for (auto left = span; left.count() > 0; left = std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now())) {
        poll(nullptr, 0, static_cast<int>(left.count()));
    }
}

extern "C" void onCrash(int signal, siginfo_t* info, void* context) {
    if (takeReportOrWait()) {
        const bool flushed = flushLog();
        if (g_listening.load()) writeReport(signal, info, context, flushed);
    }
    bool handled = false;
    for (size_t i = 0; i < std::size(CRASHES); ++i) {
        if (CRASHES[i] != signal) continue;
        sigaction(signal, &g_before[i], nullptr);
        handled = g_before[i].sa_handler != SIG_DFL && g_before[i].sa_handler != SIG_IGN;
    }
    // What handled the signal before now gets it. After a fault from the system, returning runs the faulting instruction again. A signal that was sent would not come again by itself, and with no earlier handler the process must end, so those are raised again. The raised one is held until this handler returns.
    if (!handled || info->si_code <= 0) std::raise(signal);
}

void listenForCrashes() {
    // backtrace() allocates on first use, so use it now and not in a crash.
    void* warm[1];
    backtrace(warm, 1);
    // Thread-local and not static, because a static would be destroyed on whichever thread calls exit().
    thread_local const CrashStack t_kept;

    struct sigaction action{};
    action.sa_sigaction = onCrash;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (size_t i = 0; i < std::size(CRASHES); ++i) sigaction(CRASHES[i], &action, &g_before[i]);
}

#else

std::string_view exceptionName(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:    return "an access violation (memory it may not reach)";
        case EXCEPTION_IN_PAGE_ERROR:       return "a page that could not be read in";
        case EXCEPTION_STACK_OVERFLOW:      return "a stack overflow";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:  return "an integer divided by zero";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "an illegal instruction";
        case EXCEPTION_PRIV_INSTRUCTION:    return "a privileged instruction";
        case EXCEPTION_BREAKPOINT:          return "a breakpoint, as a failed check stops a program";
        default:                            return "an exception";
    }
}

const void* returnAddress(const CONTEXT* stopped) {
#if defined(__x86_64__)
    // A call pushes the return address on the top of the stack.
    return *reinterpret_cast<void* const*>(stopped->Rsp);
#elif defined(__aarch64__)
    return reinterpret_cast<const void*>(stopped->Lr);
#else
    static_cast<void>(stopped);
    return nullptr;
#endif
}

size_t readStack(const CONTEXT* stopped, void** frames) {
#if defined(__x86_64__)
    // RtlCaptureStackBackTrace stops at a function that no unwind table lists, and Clang lists none for a leaf function without a frame. By the x64 rules, such a function's return address is at the top of the stack. Each frame must lie higher than the one before and no higher than the stack's base: that memory is committed, so it is safe to read.
    CONTEXT context{};
    if (stopped) {
        context = *stopped;
    } else {
        RtlCaptureContext(&context);
    }
    const auto base = reinterpret_cast<DWORD64>(reinterpret_cast<const NT_TIB*>(NtCurrentTeb())->StackBase);
    size_t count = 0;
    while (count < MOST_FRAMES && context.Rip != 0) {
        frames[count++] = reinterpret_cast<void*>(context.Rip);
        const DWORD64 below = context.Rsp;

        DWORD64 image = 0;
        PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
        if (function) {
            void*   handlerData = nullptr;
            DWORD64 established = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &handlerData, &established, nullptr);
        } else if (context.Rsp + sizeof(DWORD64) <= base) {
            context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp += sizeof(DWORD64);
        }
        if (context.Rsp <= below || context.Rsp > base) break;
    }
    return count;
#else
    // This starts at this very frame, and addStack() leaves out the handler's.
    static_cast<void>(stopped);
    return RtlCaptureStackBackTrace(0, MOST_FRAMES, frames, nullptr);
#endif
}

wchar_t g_moduleWide[LONGEST_PATH];      ///< A frame's module name as Windows gives it. Static, because a crashed stack has no room for it; only the reporting thread uses it.
char    g_moduleNamed[LONGEST_PATH * 3];  ///< The same name in UTF-8, at most three bytes for each UTF-16 unit.

void sayFrame(File file, size_t index, const void* address) {
    constexpr DWORD BY_ADDRESS = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
        | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;

    say(file, "  #");
    sayNumber(file, index);
    say(file, " ");
    // A null address has no module, but GetModuleHandleExW would return the executable's.
    HMODULE module = nullptr;
    if (!address || !GetModuleHandleExW(BY_ADDRESS, static_cast<LPCWSTR>(address), &module) || !module) {
        sayHex(file, reinterpret_cast<uintptr_t>(address));
        say(file, " in no module\n");
        return;
    }
    // Its offset from the module's start.
    sayHex(file, reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module));
    say(file, " ");
    const DWORD length = GetModuleFileNameW(module, g_moduleWide, static_cast<DWORD>(LONGEST_PATH));
    const int   bytes  = WideCharToMultiByte(
        CP_UTF8,
        0,
        g_moduleWide,
        static_cast<int>(length),
        g_moduleNamed,
        sizeof(g_moduleNamed),
        nullptr,
        nullptr
    );
    say(file, bytes > 0 ? std::string_view(g_moduleNamed, static_cast<size_t>(bytes)) : std::string_view("?"));
    say(file, "\n");
}

File createFile() {
    return CreateFileW(g_path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void writeAll(File file, std::string_view text) {
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr);
}

BOOL CALLBACK onDump(void*, MINIDUMP_CALLBACK_INPUT* input, MINIDUMP_CALLBACK_OUTPUT*) {
    ++g_steps;
    // True keeps a module or a thread in the dump. To every other question, false changes nothing.
    switch (input->CallbackType) {
        case ModuleCallback:
        case ThreadCallback:
        case ThreadExCallback:
        case IncludeModuleCallback:
        case IncludeThreadCallback: return TRUE;
        default:                    return FALSE;
    }
}

void writeMinidump(EXCEPTION_POINTERS* exception) {
    const File file = createFile();
    if (file == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION thrown{};

    thrown.ThreadId          = GetCurrentThreadId();
    thrown.ExceptionPointers = exception;
    thrown.ClientPointers    = FALSE;
    MINIDUMP_EXCEPTION_INFORMATION* at = exception ? &thrown : nullptr;
    MINIDUMP_CALLBACK_INFORMATION told{onDump, nullptr};
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, at, nullptr, &told);
    CloseHandle(file);
}

Stamp utcNow() {
    SYSTEMTIME now;
    GetSystemTime(&now);
    Stamp at;

    at.year   = now.wYear;
    at.month  = now.wMonth;
    at.day    = now.wDay;
    at.hour   = now.wHour;
    at.minute = now.wMinute;
    at.second = now.wSecond;
    return at;
}

void writeReport(EXCEPTION_POINTERS* exception, const void* top, bool flushed) {
    const Stamp at  = utcNow();
    const File file = namePath(at, GetCurrentProcessId(), ".txt") ? createFile() : INVALID_HANDLE_VALUE;

    const EXCEPTION_RECORD* record = exception ? exception->ExceptionRecord : nullptr;
    bool jumped = false;
    if (record) {
        const DWORD code = record->ExceptionCode;

        // The second word of an access violation is the memory it tried to reach.
        const bool faulted = code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR;
        const bool fault   = faulted && record->NumberParameters >= 2;
        const uintptr_t reached = fault ? record->ExceptionInformation[1] : 0;
        sayHeading(file, exceptionName(code), fault ? &reached : nullptr, flushed);
        // If the fault was fetching the instruction itself, the program jumped to a place with no code.
        jumped = fault && code == EXCEPTION_ACCESS_VIOLATION && reached == reinterpret_cast<uintptr_t>(top);
        say(file, "Its code: ");
        sayHex(file, code, 8);
        say(file, "\n");
    } else {
        sayHeading(file, "abort(), as a failed check or an uncaught exception does", nullptr, flushed);
    }
    say(file, "Stack, the top first: each frame's offset in its module, which llvm-addr2line --relative-address -e <the module> reads; the minidump beside it holds every thread's, for a debugger\n");
    const void* returnTo = jumped ? returnAddress(exception->ContextRecord) : nullptr;
    if (returnTo) {
        sayStrayCall(file, top, returnTo);
    } else {
        // An abort has no context, so its stack is read from here.
        void* frames[MOST_FRAMES];
        const size_t count = readStack(exception ? exception->ContextRecord : nullptr, frames);
        sayStack(file, frames, count, top);
    }
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);

    if (namePath(at, GetCurrentProcessId(), ".dmp")) writeMinidump(exception);
}

LPTOP_LEVEL_EXCEPTION_FILTER g_filterBefore = nullptr;  ///< Gets the exception next.
void (*g_abortBefore)(int)   = SIG_DFL;                 ///< What handled abort()'s signal before.

uint64_t threadId() {
    return GetCurrentThreadId();
}

void rest(std::chrono::milliseconds span) {
    Sleep(static_cast<DWORD>(span.count()));
}

LONG WINAPI onException(EXCEPTION_POINTERS* exception) {
    if (takeReportOrWait()) {
        const bool flushed = flushLog();
        if (g_listening.load()) writeReport(exception, exception->ExceptionRecord->ExceptionAddress, flushed);
    }
    return g_filterBefore ? g_filterBefore(exception) : EXCEPTION_CONTINUE_SEARCH;
}

extern "C" void onAbort(int signal) {
    // The C runtime resets the handler to the default before it calls this one. Install it again at once, or a second abort() would end the process before the first one's report is complete.
    std::signal(SIGABRT, onAbort);
    if (takeReportOrWait()) {
        const bool flushed = flushLog();
        // Where abort()'s signal called this handler, so the handler's own frames are left out.
        if (g_listening.load()) writeReport(nullptr, __builtin_return_address(0), flushed);
    }
    const bool handled = g_abortBefore != SIG_DFL && g_abortBefore != SIG_IGN && g_abortBefore != SIG_ERR;
    if (!handled) return;
    // If the earlier handler aborts again, the process then ends instead of coming back here.
    std::signal(SIGABRT, SIG_DFL);
    g_abortBefore(signal);
}

void listenForCrashes() {
    thread_local const CrashStack t_kept;
    g_filterBefore = SetUnhandledExceptionFilter(onException);
    g_abortBefore  = std::signal(SIGABRT, onAbort);
}

#endif

} // namespace

#if !defined(_WIN32)
struct CrashStack::Kept {
    std::unique_ptr<char[]> stack;  ///< Left unwritten, so that its pages take no memory until a crash runs on them.
    stack_t                 before{};
};

CrashStack::CrashStack() : m_kept(std::make_unique<Kept>()) {
    // The frame of the processor's registers that the system puts on the stack, which grows with them, and what the system holds a handler to need.
    const size_t bytes = static_cast<size_t>(sysconf(_SC_MINSIGSTKSZ)) + static_cast<size_t>(sysconf(_SC_SIGSTKSZ));
    m_kept->stack.reset(new char[bytes]);
    stack_t stack{};

    stack.ss_sp   = m_kept->stack.get();
    stack.ss_size = bytes;
    if (sigaltstack(&stack, &m_kept->before) != 0) {
        LOG_WARNING("No stack of its own for a crash's report: a stack overflow on this thread will leave none");
        m_kept.reset();
    }
}

CrashStack::~CrashStack() {
    if (m_kept) sigaltstack(&m_kept->before, nullptr);
}
#else
struct CrashStack::Kept {};

constexpr ULONG REPORT_STACK_BYTES = 64 * 1024;  ///< What a thread keeps for its own overflow's report and minidump.

CrashStack::CrashStack() {
    ULONG guarantee = REPORT_STACK_BYTES;
    if (!SetThreadStackGuarantee(&guarantee)) {
        LOG_WARNING(
            "No stack kept for a crash's report (error %lu): a stack overflow on this thread will leave none",
            GetLastError()
        );
    }
}

CrashStack::~CrashStack() = default;
#endif

void reportCrashes(const std::filesystem::path& folder, const std::string& about) {
    const bool first = VKM_GUARD(
        !g_listening.load(),
        "reportCrashes called a second time: reports go in '%s', not '%s'",
        std::filesystem::path(g_path, g_path + g_folderEnd).string().c_str(),
        folder.string().c_str()
    );
    if (!first) return;
    // The working folder may have changed by the time of a crash.
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(folder, error);
    std::filesystem::create_directories(absolute, error);
    if (error) {
        LOG_WARNING("Crash reports cannot go in '%s': %s", folder.string().c_str(), error.message().c_str());
    }

    // Both are copied now, so a crash reads nothing that the process has already destroyed as it exits.
    const auto& named = absolute.native();
    if (named.size() + 1 + LONGEST_NAME + 1 <= LONGEST_PATH) {
        std::copy(named.begin(), named.end(), g_path);
        g_folderEnd = named.size();
    } else {
        LOG_WARNING(
            "Crash reports cannot go in '%s': its path leaves a report's name no room in the %zu characters a path has",
            folder.string().c_str(),
            LONGEST_PATH - 1
        );
    }
    static const std::string& s_about = *new std::string(about.empty() || about.back() == '\n' ? about : about + "\n");
    g_about = s_about;
    g_listening.store(true);
    listenForCrashes();
}

void showFailure(const std::string& title, const std::string& message) {
#if defined(_WIN32)
    // A box only where standard error goes nowhere, as for a program started from the desktop. Whatever reads it, such as the program that started this one, would wait on the box.
    const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err == nullptr || err == INVALID_HANDLE_VALUE) {
        const auto wide = [](const std::string& text) {
            const int length = MultiByteToWideChar(
                CP_UTF8,
                0,
                text.data(),
                static_cast<int>(text.size()),
                nullptr,
                0
            );
            std::wstring widened(static_cast<size_t>(length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), widened.data(), length);
            return widened;
        };
        MessageBoxW(nullptr, wide(message).c_str(), wide(title).c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        return;
    }
#endif
    std::fprintf(stderr, "%s: %s\n", title.c_str(), message.c_str());
}

} // namespace Vkm::Platform
