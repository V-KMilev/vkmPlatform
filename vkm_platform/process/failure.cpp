#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/failure.h"

#include <algorithm>
#include <atomic>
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

// After the Windows headers' one way in, which it needs first.
#if defined(_WIN32)
    #include <dbghelp.h>
#endif

namespace Vkm::Platform {

namespace {

constexpr int MOST_FRAMES = 64;  ///< The frames a report reads from the top of the stack: where the crash is, and what called it; a deeper stack is said to go on.

constexpr size_t REPORT_BYTES = 32 * 1024;  ///< The most text a report holds, kept where no heap is needed: its about and 64 frames named by paths far longer than most; the rest is cut, which the report says.

constexpr size_t ABOUT_BYTES = REPORT_BYTES / 2;  ///< The most of reportCrashes' about a report keeps, so what crashed and its stack have the rest.

#if defined(_WIN32)
constexpr size_t LONGEST_PATH = 32768;  ///< The longest path Windows takes, in UTF-16 units with its NUL: past MAX_PATH where long paths are on.
#else
constexpr size_t LONGEST_PATH = PATH_MAX;  ///< The longest path Linux opens, with its NUL.
#endif

constexpr size_t LONGEST_NAME = 6 + 8 + 1 + 6 + 1 + 20 + 4;  ///< A report's longest name: "crash-", the date's 8 digits, "-", the time's 6, "-", a 64-bit process id's 20 and ".txt" or ".dmp".

constexpr int LONGEST_WAIT_SECONDS = 10;  ///< How long a second crash waits for the first's report: far longer than one takes, so only a report stuck, as on a lock that crash holds, is cut short.

constexpr size_t REPORT_STACK_BYTES = 64 * 1024;  ///< The stack a CrashStack keeps for the report, so its thread's own overflow is reported: far more than the text report takes, which is on disk before a minidump is begun.

std::atomic<bool>     g_listening{false};  ///< Whether reportCrashes has run: set after it puts its folder in g_path and its about in g_text, and read by a handler before it reads them, so a crash on any thread finds them whole.
std::atomic<uint64_t> g_reporter{0};       ///< The thread writing the report, the first to crash, by the system's id; 0 before a crash.

template<size_t Capacity>
class Text {
    public:
        Text()  = default;
        ~Text() = default;

        Text(const Text& other) = delete;
        Text& operator=(const Text& other) = delete;

        Text(Text && other) = delete;
        Text& operator=(Text && other) = delete;

    public:
        void add(std::string_view text) {
            for (const char c : text) {
                m_cut = m_cut || m_size == Capacity;
                if (m_cut) return;
                m_bytes[m_size++] = c;
            }
        }

        void addNumber(uint64_t value, int digits = 1) {
            char reversed[20];  // The digits of the largest uint64_t.
            int count = 0;
            do {
                reversed[count++] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value != 0 || count < digits);
            while (count > 0) add(std::string_view(&reversed[--count], 1));
        }

        void addHex(uint64_t value, int digits = 16) {
            constexpr std::string_view DIGITS = "0123456789abcdef";
            add("0x");
            bool shown = false;
            for (int digit = 15; digit >= 0; --digit) {
                const uint64_t nibble = (value >> (digit * 4)) & 0xf;
                shown = shown || nibble != 0 || digit < digits;
                if (shown) add(DIGITS.substr(nibble, 1));
            }
        }

        std::string_view view() const { return {m_bytes, m_size}; }

        bool cut() const { return m_cut; }

    private:
        char   m_bytes[Capacity] = {};     ///< Fixed, as the heap may be what crashed; what does not fit is cut.
        size_t m_size            = 0;
        bool   m_cut             = false;  ///< Whether text was added that did not fit.
};

using ReportText = Text<REPORT_BYTES>;

constexpr std::string_view DEEPER = "The stack goes on below: a report reads its top 64 frames.\n";  ///< Written after a stack MOST_FRAMES deep or deeper.
constexpr std::string_view CUT    = "The report is cut here: it holds 32 KiB of text.\n";             ///< Written after a report that REPORT_BYTES did not hold.

static_assert(MOST_FRAMES == 64 && REPORT_BYTES == 32 * 1024, "DEEPER and CUT name both");

ReportText                        g_text;                       ///< The report's text: reportCrashes' about, then the reporting thread's alone (g_reporter).
std::filesystem::path::value_type g_path[LONGEST_PATH];  ///< The file it goes in, as the system names files: reportCrashes' folder, then each file's name.
size_t                            g_folderEnd = 0;              ///< Where the folder ends in g_path; 0 when there is none.

struct Stamp {
    int year   = 0;
    int month  = 0;
    int day    = 0;
    int hour   = 0;
    int minute = 0;
    int second = 0;
};

bool namePath(const Stamp& at, uint64_t pid, std::string_view extension) {
    Text<LONGEST_NAME + 1> name;  // One more for a year past 9999, its name then held to the path's room below.
    name.add("crash-");
    name.addNumber(static_cast<uint64_t>(at.year), 4);
    name.addNumber(static_cast<uint64_t>(at.month), 2);
    name.addNumber(static_cast<uint64_t>(at.day), 2);
    name.add("-");
    name.addNumber(static_cast<uint64_t>(at.hour), 2);
    name.addNumber(static_cast<uint64_t>(at.minute), 2);
    name.addNumber(static_cast<uint64_t>(at.second), 2);
    name.add("-");
    name.addNumber(pid);
    name.add(extension);

    if (g_folderEnd == 0 || g_folderEnd + 1 + name.view().size() + 1 > LONGEST_PATH) return false;
    size_t end = g_folderEnd;
    g_path[end++] = std::filesystem::path::preferred_separator;
    for (const char c : name.view()) g_path[end++] = static_cast<std::filesystem::path::value_type>(c);
    g_path[end] = 0;
    return true;
}

void addHeading(ReportText& text, std::string_view what, const uintptr_t* reached, bool flushed) {
    text.add("Crashed: ");
    text.add(what);
    if (reached) {
        text.add(", at memory ");
        text.addHex(*reached);
    }
    text.add("\n");
    if (!flushed) text.add("The log's last lines may be missing: they were not all written out before the crash's own.\n");
}

void addFrame(ReportText& text, size_t index, const void* address);

void addStrayCall(ReportText& text, const void* top, const void* returnTo) {
    addFrame(text, 0, top);
    addFrame(text, 1, static_cast<const char*>(returnTo) - 1);
    text.add("It jumped where no code is: #1 is the return address on the stack, its caller's for a call, and the frames below it are not read.\n");
}

void addStack(ReportText& text, void* const* frames, size_t count, const void* top) {
    // The handler's own frames are above the crash's: from where the crash stopped, when it is among them.
    size_t first = 0;
    while (first < count && frames[first] != top) ++first;
    const bool found = first < count;
    size_t     index = 0;
    if (!found) {
        first = 0;
        if (top) addFrame(text, index++, top);
    }
    for (size_t i = first; i < count; ++i) {
        // Below the top each is a return address, given less one, so it names the call.
        const auto* frame = static_cast<const char*>(frames[i]);
        addFrame(text, index++, found && i == first ? frame : frame - 1);
    }
}

uint64_t threadId();

void waitForTheEnd();

bool takeReportOrWait() {
    const uint64_t self = threadId();
    uint64_t reporter   = 0;
    if (g_reporter.compare_exchange_strong(reporter, self)) return true;
    // A crash inside the report that comes back here, on the reporting thread, writes no second one.
    if (reporter != self) waitForTheEnd();
    return false;
}

#if !defined(_WIN32)

constexpr int CRASHES[] = {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT};

struct sigaction g_before[std::size(CRASHES)] = {};  ///< What each of CRASHES did before the handler, which it hands the signal back to.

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
    // On the stack's top, where a call pushed it.
    return *reinterpret_cast<void* const*>(stopped->uc_mcontext.gregs[REG_RSP]);
#elif defined(__aarch64__)
    return reinterpret_cast<const void*>(stopped->uc_mcontext.regs[30]);
#else
    static_cast<void>(stopped);
    return nullptr;
#endif
}

void addFrame(ReportText& text, size_t index, const void* address) {
    text.add("  #");
    text.addNumber(index);
    text.add(" ");
    Dl_info   found{};
    link_map* module = nullptr;
    if (dladdr1(address, &found, reinterpret_cast<void**>(&module), RTLD_DL_LINKMAP) == 0 || !module) {
        text.addHex(reinterpret_cast<uintptr_t>(address));
        text.add(" in no module\n");
        return;
    }
    // Less the module's load bias: the address its file states, which addr2line takes.
    text.addHex(reinterpret_cast<uintptr_t>(address) - module->l_addr);
    text.add(" ");
    text.add(found.dli_fname ? found.dli_fname : "?");
    if (found.dli_sname) {
        text.add(" (");
        text.add(found.dli_sname);
        text.add("+");
        text.addHex(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(found.dli_saddr), 1);
        text.add(")");
    }
    text.add("\n");
}

Stamp utcNow() {
    // Worked out here: the C library's calendar may take a lock the crash holds.
    const int64_t seconds = static_cast<int64_t>(std::time(nullptr));
    const int64_t inDay   = seconds % 86400;

    // Howard Hinnant's days-to-civil, from the days since 1970-01-01.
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

void writeAll(int file, std::string_view text) {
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

    // Only the system's own fault (si_code above 0) names memory: in a signal a process sent, as kill does, those bytes are the sender's pid and uid; SI_KERNEL, as x86-64 gives a wild pointer's general-protection fault, names none.
    const bool faulted = signal == SIGSEGV || signal == SIGBUS;
    const bool fault   = faulted && info->si_code > 0 && info->si_code != SI_KERNEL;
    const uintptr_t reached = reinterpret_cast<uintptr_t>(info->si_addr);
    addHeading(g_text, signalName(signal), fault ? &reached : nullptr, flushed);
    g_text.add("Stack, the top first: each frame's address in its module, which addr2line -e <the module's symbols> reads\n");
    // Written before the stack is read, which may wait on the loader's lock: a report stuck there still says what crashed.
    writeAll(file, g_text.view());
    const size_t written = g_text.view().size();
    const void* top = stoppedAt(context);
    // A fault fetching the instruction it stopped at: it jumped where no code is, as a call through a null, dangling or data pointer does, and the unwinder, finding no frame there, may fault reading it.
    const bool  jumped   = fault && signal == SIGSEGV && info->si_addr == top;
    const void* returnTo = jumped ? returnAddress(context) : nullptr;
    bool deeper = false;
    if (returnTo) {
        addStrayCall(g_text, top, returnTo);
    } else {
        void*     frames[MOST_FRAMES];
        const int count = backtrace(frames, MOST_FRAMES);
        addStack(g_text, frames, static_cast<size_t>(count), top);
        deeper = count == MOST_FRAMES;
    }
    writeAll(file, g_text.view().substr(written));
    if (deeper) writeAll(file, DEEPER);
    if (g_text.cut()) writeAll(file, CUT);
    ::close(file);
}

uint64_t threadId() {
    return static_cast<uint64_t>(syscall(SYS_gettid));
}

void waitForTheEnd() {
    // poll() and clock_gettime(), which POSIX lets a handler call, to a deadline: a signal that cuts a wait short leaves the rest of it.
    const auto now = [] {
        timespec at{};
        clock_gettime(CLOCK_MONOTONIC, &at);
        return static_cast<int64_t>(at.tv_sec) * 1000 + at.tv_nsec / 1000000;
    };
    const int64_t end = now() + LONGEST_WAIT_SECONDS * 1000;
    for (int64_t left = end - now(); left > 0; left = end - now()) poll(nullptr, 0, static_cast<int>(left));
}

extern "C" void onCrash(int signal, siginfo_t* info, void* context) {
    if (takeReportOrWait()) {
        const bool flushed = Log::flushAtCrash();
        if (g_listening.load()) writeReport(signal, info, context, flushed);
    }
    bool handled = false;
    for (size_t i = 0; i < std::size(CRASHES); ++i) {
        if (CRASHES[i] != signal) continue;
        sigaction(signal, &g_before[i], nullptr);
        handled = g_before[i].sa_handler != SIG_DFL && g_before[i].sa_handler != SIG_IGN;
    }
    // What was there before has it. A handler, as a profiler's or a sanitizer's, sees a fault as the system gave it, as the fault comes again once this one returns; anything else is raised again, held until then, so with no handler the process ends as the crash would have ended it, though a fault would not come again.
    if (!handled || info->si_code <= 0) std::raise(signal);
}

void listenForCrashes() {
    // backtrace() loads its unwinder on first use, which allocates: now, not in a crash.
    void* warm[1];
    backtrace(warm, 1);
    // The caller's for its thread's life, ended on that thread: a static's end runs on whichever thread calls exit.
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
    // On the stack's top, where a call pushed it.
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
    // Unwound here: RtlCaptureStackBackTrace ends at a function no unwind table lists, as Clang lists no leaf that keeps no frame, and the x64 rules read such a function's return address at the stack's top. Each frame unwound is higher on the stack, all of which is committed from where it stopped to its base: a frame that is not, or is past the base, ends the walk.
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
    // From this frame: addStack leaves out the handler's frames above where the crash stopped.
    static_cast<void>(stopped);
    return RtlCaptureStackBackTrace(0, MOST_FRAMES, frames, nullptr);
#endif
}

wchar_t g_moduleWide[LONGEST_PATH];      ///< A frame's module as Windows names it: static, as the stack a crash leaves has no room for it, and the reporting thread's alone.
char    g_moduleNamed[LONGEST_PATH * 3];  ///< The same in UTF-8, at most three bytes for each UTF-16 unit.

void addFrame(ReportText& text, size_t index, const void* address) {
    constexpr DWORD BY_ADDRESS = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
        | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;

    text.add("  #");
    text.addNumber(index);
    text.add(" ");
    // A null address is asked for no module: GetModuleHandleExW would name the executable's.
    HMODULE module = nullptr;
    if (!address || !GetModuleHandleExW(BY_ADDRESS, static_cast<LPCWSTR>(address), &module) || !module) {
        text.addHex(reinterpret_cast<uintptr_t>(address));
        text.add(" in no module\n");
        return;
    }
    // Its offset from the module's start, as its address there.
    text.addHex(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module));
    text.add(" ");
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
    text.add(bytes > 0 ? std::string_view(g_moduleNamed, static_cast<size_t>(bytes)) : std::string_view("?"));
    text.add("\n");
}

HANDLE createFile() {
    return CreateFileW(g_path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void writeAll(HANDLE file, std::string_view text) {
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr);
}

void writeMinidump(EXCEPTION_POINTERS* exception) {
    const HANDLE file = createFile();
    if (file == INVALID_HANDLE_VALUE) return;
    MINIDUMP_EXCEPTION_INFORMATION thrown{};

    thrown.ThreadId          = GetCurrentThreadId();
    thrown.ExceptionPointers = exception;
    thrown.ClientPointers    = FALSE;
    MINIDUMP_EXCEPTION_INFORMATION* at = exception ? &thrown : nullptr;
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, at, nullptr, nullptr);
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
    const Stamp at    = utcNow();
    const HANDLE file = namePath(at, GetCurrentProcessId(), ".txt") ? createFile() : INVALID_HANDLE_VALUE;

    const EXCEPTION_RECORD* record = exception ? exception->ExceptionRecord : nullptr;
    bool jumped = false;
    if (record) {
        const DWORD code = record->ExceptionCode;

        // An access violation's second word is the memory it reached for.
        const bool faulted = code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR;
        const bool fault   = faulted && record->NumberParameters >= 2;
        const uintptr_t reached = fault ? record->ExceptionInformation[1] : 0;
        addHeading(g_text, exceptionName(code), fault ? &reached : nullptr, flushed);
        // A fault fetching the instruction it stopped at: it jumped where no code is, as a call through a null, dangling or data pointer does.
        jumped = fault && code == EXCEPTION_ACCESS_VIOLATION && reached == reinterpret_cast<uintptr_t>(top);
        g_text.add("Its code: ");
        g_text.addHex(code, 8);
        g_text.add("\n");
    } else {
        addHeading(g_text, "abort(), as a failed check or an uncaught exception does", nullptr, flushed);
    }
    g_text.add("Stack, the top first: each frame's offset in its module, which llvm-addr2line --relative-address -e <the module> reads; the minidump beside it holds every thread's, for a debugger\n");
    // Written before the stack is read, which may wait on the loader's lock: a report stuck there still says what crashed.
    writeAll(file, g_text.view());
    const size_t written  = g_text.view().size();
    const void*  returnTo = jumped ? returnAddress(exception->ContextRecord) : nullptr;
    bool deeper = false;
    if (returnTo) {
        addStrayCall(g_text, top, returnTo);
    } else {
        // From the crash's own context; an abort's, which has none, from here.
        void* frames[MOST_FRAMES];
        const size_t count = readStack(exception ? exception->ContextRecord : nullptr, frames);
        addStack(g_text, frames, count, top);
        deeper = count == MOST_FRAMES;
    }
    writeAll(file, g_text.view().substr(written));
    if (deeper) writeAll(file, DEEPER);
    if (g_text.cut()) writeAll(file, CUT);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);

    if (namePath(at, GetCurrentProcessId(), ".dmp")) writeMinidump(exception);
}

LPTOP_LEVEL_EXCEPTION_FILTER g_filterBefore = nullptr;  ///< The filter installed before, which the exception goes on to.
void (*g_abortBefore)(int)   = SIG_DFL;                 ///< What abort()'s signal did before.

uint64_t threadId() {
    return GetCurrentThreadId();
}

void waitForTheEnd() {
    Sleep(LONGEST_WAIT_SECONDS * 1000);
}

LONG WINAPI onException(EXCEPTION_POINTERS* exception) {
    if (takeReportOrWait()) {
        const bool flushed = Log::flushAtCrash();
        if (g_listening.load()) writeReport(exception, exception->ExceptionRecord->ExceptionAddress, flushed);
    }
    // On to the filter before, or the system's handling, which ends the process.
    return g_filterBefore ? g_filterBefore(exception) : EXCEPTION_CONTINUE_SEARCH;
}

extern "C" void onAbort(int signal) {
    // Put back first: the C runtime sets the default before it calls a handler, which would end the process at a second abort() before the first's report is whole.
    std::signal(SIGABRT, onAbort);
    if (takeReportOrWait()) {
        const bool flushed = Log::flushAtCrash();
        // From where abort()'s signal called this handler, so the handler's own frames are left out.
        if (g_listening.load()) writeReport(nullptr, __builtin_return_address(0), flushed);
    }
    const bool handled = g_abortBefore != SIG_DFL && g_abortBefore != SIG_IGN && g_abortBefore != SIG_ERR;
    if (!handled) return;
    // The default, as the C runtime leaves it for a handler: the one before, aborting again, ends the process rather than coming back here.
    std::signal(SIGABRT, SIG_DFL);
    g_abortBefore(signal);
}

void listenForCrashes() {
    // The caller's for its thread's life, as on Linux.
    thread_local const CrashStack t_kept;
    g_filterBefore = SetUnhandledExceptionFilter(onException);
    g_abortBefore  = std::signal(SIGABRT, onAbort);
}

#endif

} // namespace

#if !defined(_WIN32)
struct CrashStack::Kept {
    char    stack[REPORT_STACK_BYTES];  ///< Left unwritten, so its pages are not taken until a crash runs on them.
    stack_t before;
};

CrashStack::CrashStack() : m_kept(new Kept) {
    stack_t stack{};

    stack.ss_sp   = m_kept->stack;
    stack.ss_size = REPORT_STACK_BYTES;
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
    // Absolute, as a crash writes its report whatever the working folder is by then.
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(folder, error);
    std::filesystem::create_directories(absolute, error);
    if (error) {
        LOG_WARNING("Crash reports cannot go in '%s': %s", folder.string().c_str(), error.message().c_str());
    }

    // Held here from now on, so a crash reads neither the heap nor what may be gone as the process exits.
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
    const std::string_view kept = std::string_view(about).substr(0, ABOUT_BYTES);
    if (kept.size() < about.size()) {
        LOG_WARNING("A crash report keeps the first %zu bytes of the %zu it is told of the program", kept.size(), about.size());
    }
    g_text.add(kept);
    if (!kept.empty() && kept.back() != '\n') g_text.add("\n");
    g_listening.store(true);
    listenForCrashes();
}

void showFailure(const std::string& title, const std::string& message) {
#if defined(_WIN32)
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
#else
    std::fprintf(stderr, "%s: %s\n", title.c_str(), message.c_str());
#endif
}

} // namespace Vkm::Platform
