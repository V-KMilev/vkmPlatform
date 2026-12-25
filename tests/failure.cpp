// Tests crash reports and the message of a failed start.

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <atomic>
    #include <climits>
    #include <dlfcn.h>
    #include <fcntl.h>
    #include <link.h>
    #include <pthread.h>
    #include <signal.h>
    #include <sys/time.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"
#include "vkm_log/log_file.h"
#include "vkm_log/logger.h"

#include "vkm_platform/detail/crash_stack.h"
#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/failure.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "process_helpers.h"

using namespace Vkm::PlatformTest;

namespace {

using Vkm::Platform::ChildProcess;
using Vkm::Platform::DynamicLibrary;
using Vkm::Test::scratch;

std::string reportIn(const fs::path& folder) {
    std::vector<fs::path> reports;
    std::error_code error;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder, error)) {
        const std::string name = entry.path().filename().string();
        const bool found = name.rfind("crash-", 0) == 0 && entry.path().extension() == ".txt";
        if (found) reports.push_back(entry.path());
    }
    return reports.size() == 1 ? Vkm::Test::readText(reports.front()) : std::string();
}

#if defined(_WIN32)
bool wholeDump(const fs::path& folder) {
    std::error_code error;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder, error)) {
        if (entry.path().extension() != ".dmp") continue;
        const std::string dump = Vkm::Test::readText(entry.path());
        const auto word = [&](size_t at) {
            uint32_t value = 0;
            if (at + sizeof(value) <= dump.size()) std::memcpy(&value, dump.data() + at, sizeof(value));
            return size_t{value};
        };
        // The header gives the count of streams and where their list is. Each entry of the list is a type, a size and a place.
        const size_t streams = word(8);
        const size_t listed  = word(12);
        bool whole = dump.compare(0, 4, "MDMP") == 0 && streams > 0 && listed + streams * 12 <= dump.size();
        for (size_t stream = 0; whole && stream < streams; ++stream) {
            whole = word(listed + stream * 12 + 8) + word(listed + stream * 12 + 4) <= dump.size();
        }
        return whole;
    }
    return false;
}
#endif

std::string frameLine(const std::string& report, size_t index) {
    const std::string mark = "#" + std::to_string(index) + " ";
    const size_t at = report.find(mark);
    if (at == std::string::npos) return {};
    return report.substr(at, report.find('\n', at) - at);
}

std::optional<uintptr_t> frameAddress(const std::string& report, size_t index) {
    const std::string line = frameLine(report, index);
    if (line.empty()) return std::nullopt;
    return static_cast<uintptr_t>(std::strtoull(line.c_str() + line.find(' ') + 1, nullptr, 16));
}

uintptr_t inModule(const DynamicLibrary& library, const char* symbol) {
    void* const address = library.symbol(symbol);
#if defined(_WIN32)
    HMODULE module = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        static_cast<LPCWSTR>(address),
        &module
    );
    return reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
#else
    Dl_info   found{};
    link_map* module = nullptr;
    dladdr1(address, &found, reinterpret_cast<void**>(&module), RTLD_DL_LINKMAP);
    return reinterpret_cast<uintptr_t>(address) - module->l_addr;
#endif
}

// Where the fixture library's function symbol ends, as an address like inModule() gives. Windows keeps no size of a function, so there it is where the library's next exported function starts, or UINTPTR_MAX after the last one.
uintptr_t functionEnd(const DynamicLibrary& library, const char* symbol) {
    const uintptr_t start = inModule(library, symbol);
#if defined(_WIN32)
    uintptr_t next = UINTPTR_MAX;
    for (const char* other : {"vkmFixtureAnswer", "vkmFixtureCrash", "vkmFixtureCrashWild", "vkmFixtureCallNull",
                              "vkmFixtureCallStray", "vkmFixtureCallData", "vkmFixtureOverflow", "vkmFixtureCrashAtUnload"}) {
        const uintptr_t at = inModule(library, other);
        if (at > start) next = std::min(next, at);
    }
    return next;
#else
    Dl_info found{};
    void*   entry = nullptr;
    dladdr1(library.symbol(symbol), &found, &entry, RTLD_DL_SYMENT);
    return entry ? start + static_cast<const ElfW(Sym)*>(entry)->st_size : UINTPTR_MAX;
#endif
}

const std::string DEEPER = "The stack goes on below: a report reads its top 64 frames.\n";  ///< How a report ends when the stack goes on past what it reads.

#if !defined(_WIN32)
// Whether the main thread sleeps inside its handler of @p signal, which the system blocks meanwhile.
bool mainSleepsIn(int signal) {
    const std::string main    = std::to_string(getpid());
    const std::string status  = Vkm::Test::readText("/proc/self/task/" + main + "/status");
    const std::string blocked = "SigBlk:\t";
    const size_t at = status.find(blocked);
    if (at == std::string::npos || !sleeps(main)) return false;
    return (std::strtoull(status.c_str() + at + blocked.size(), nullptr, 16) >> (signal - 1) & 1) != 0;
}
#endif

} // namespace

TEST("a crash leaves a report of the program, of what crashed and of the stack") {
    const fs::path folder  = scratch() / "reports" / "made";
    const fs::path library = builtLibrary();
    const char*    symbol  = "vkmFixtureCrash";
    ChildProcess child;
    const std::vector<std::string> arguments = {"crash", folder.string(), library.string(), symbol};
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, arguments));
    runToExit(child);
    REQUIRE(!child.running());
    CHECK(child.exitCode() != 0);
    CHECK(child.exitCode() != 7);

    const std::string report = reportIn(folder);
    REQUIRE(!report.empty());
    CHECK(report.rfind("The suite's listener, crashing\n", 0) == 0);
    // The fixture writes through a null pointer.
    const auto says = [&](const std::string& text) { return report.find(text) != std::string::npos; };
    const std::string atNull = ", at memory 0x0000000000000000\n";
#if defined(_WIN32)
    CHECK(says("Crashed: an access violation (memory it may not reach)" + atNull));
    CHECK(wholeDump(folder));
#else
    CHECK(says("Crashed: SIGSEGV (memory it may not reach)" + atNull));
#endif

    // The top frame is the crashing function, in its own library, at an address the library's symbols name.
    DynamicLibrary loaded;
    REQUIRE(loaded.load(library));
    const uintptr_t crashing = inModule(loaded, symbol);
    const uintptr_t ends     = functionEnd(loaded, symbol);
    const auto top = frameAddress(report, 0);
    REQUIRE(top.has_value());
    REQUIRE(ends != UINTPTR_MAX);
    CHECK(*top >= crashing);
    CHECK(*top < ends);
    CHECK(!says(DEEPER));
    CHECK(frameLine(report, 0).find(library.filename().string()) != std::string::npos);
    // The library is named only once: the handler's own frames are left out, and the crashing function is not listed a second time.
    const std::string name = library.filename().string();
    CHECK(report.find(name, report.find(name) + 1) == std::string::npos);
    // Below it are its callers: the listener and what started it.
    if (frameLine(report, 2).empty()) Vkm::Test::fail(__FILE__, __LINE__, "no frame #2 below the crashing function, in the report:\n" + report);
}

TEST("a crash report names the library whole, even one in a very deep folder") {
    // Longer than Windows' 260 characters. A name read into a MAX_PATH buffer would lose its end, which is the file's name.
    fs::path deep = scratch();
    while (deep.string().size() < 300) deep /= "a_folder_further_down";
    const DeepCopy copy(Vkm::Platform::executableDir() / VKM_TEST_MODULE, deep);
    const fs::path& library = copy.path();
    const fs::path folder = scratch() / "reports";

    ChildProcess child;
    const std::vector<std::string> arguments = {"crash", folder.string(), library.string(), "vkmFixtureCrash"};
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, arguments));
    runToExit(child);
    REQUIRE(!child.running());
#if defined(_WIN32)
    // Exit code 6: the listener could not load the library, because Windows loads none past MAX_PATH where long paths are off.
    if (child.exitCode() == 6) Vkm::Test::skip("this system loads no library past MAX_PATH");
#endif
    CHECK(frameLine(reportIn(folder), 0).find(library.filename().string()) != std::string::npos);
}

TEST("a call to an address that holds no code leaves a report that names the caller") {
    const fs::path library = builtLibrary();
    DynamicLibrary loaded;
    REQUIRE(loaded.load(library));
    for (const char* symbol : {"vkmFixtureCallNull", "vkmFixtureCallStray", "vkmFixtureCallData"}) {
        const fs::path folder = scratch() / symbol;
        ChildProcess child;
        const std::vector<std::string> arguments = {"crash", folder.string(), library.string(), symbol};
        REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, arguments));
        runToExit(child);
        REQUIRE(!child.running());

        const std::string report = reportIn(folder);
        if (std::strcmp(symbol, "vkmFixtureCallData") != 0) {
            CHECK(frameLine(report, 0).find(" in no module") != std::string::npos);
        }
        // The frame below is the call that went there, in the function that made it. No frame is listed below that.
        const uintptr_t calling = inModule(loaded, symbol);
        const uintptr_t ends    = functionEnd(loaded, symbol);
        const auto below = frameAddress(report, 1);
        REQUIRE(below.has_value());
        REQUIRE(ends != UINTPTR_MAX);
        CHECK(*below >= calling);
        CHECK(*below < ends);
        CHECK(frameLine(report, 1).find(library.filename().string()) != std::string::npos);
        CHECK(frameLine(report, 2).empty());
        CHECK(report.find("the frames below it are not read") != std::string::npos);
    }
}

TEST("a stack overflow leaves a report, on a worker of the pool too") {
#if defined(_WIN32)
    // Wine leaves one page for an overflow's handler, whatever the thread asked for.
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) Vkm::Test::skip("Wine keeps no stack for an overflow's report");
#endif
    const fs::path library = builtLibrary();
    for (const char* where : {"caller", "worker"}) {
        const fs::path folder = scratch() / where;
        ChildProcess child;
        const std::vector<std::string> arguments = {"overflow", folder.string(), library.string(), where};
        REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, arguments));
        runToExit(child);
        CHECK(!child.running());
        CHECK(child.exitCode() != 7);
        const std::string report = reportIn(folder);
#if defined(_WIN32)
        CHECK(report.find("Crashed: a stack overflow") != std::string::npos);
        // The minidump is written after the report, within the stack that the thread keeps.
        CHECK(wholeDump(folder));
#else
        CHECK(report.find("Crashed: SIGSEGV") != std::string::npos);
#endif
        // The frames name the library where the overflow is.
        CHECK(report.find(library.filename().string()) != std::string::npos);
        CHECK(report.find(DEEPER) != std::string::npos);
    }
}

TEST("a report names every frame whole, however long its library's path is") {
#if defined(_WIN32)
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) Vkm::Test::skip("Wine keeps no stack for an overflow's report");
#endif
    fs::path deep = scratch();
    while (deep.string().size() < 3000) deep /= std::string(100, 'f');
    const DeepCopy copy(Vkm::Platform::executableDir() / VKM_TEST_MODULE, deep);
    const fs::path& library = copy.path();
    const fs::path folder = scratch() / "reports";

    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"overflow", folder.string(), library.string()}));
    runToExit(child);
    REQUIRE(!child.running());
#if defined(_WIN32)
    // Exit code 6: the listener could not load the library, because Windows loads none past MAX_PATH where long paths are off.
    if (child.exitCode() == 6) Vkm::Test::skip("this system loads no library past MAX_PATH");
#endif
    const std::string report = reportIn(folder);
    CHECK(report.find("Crashed: ") != std::string::npos);
    const auto inLibrary = [&](size_t frame) { return frameLine(report, frame).find(library.string()) != std::string::npos; };
    size_t frame = 0;
    // In a sanitizer's build the stack can run out in a function of the sanitizer, whose frames are then on top.
    while (!frameLine(report, frame).empty() && !inLibrary(frame)) ++frame;
    REQUIRE(inLibrary(frame));
    for (; !frameLine(report, frame).empty(); ++frame) CHECK(inLibrary(frame));
    // On Linux the handler's own frames are among the 64, and the report leaves them out.
    CHECK(frame > 56);
    REQUIRE(report.size() > DEEPER.size());
    CHECK(report.compare(report.size() - DEEPER.size(), std::string::npos, DEEPER) == 0);
}

#if !defined(_WIN32)
stack_t g_kept{};        ///< The stack that a CrashStack keeps for the overflow of the test below.
int     g_used[2] = {};  ///< The pipe that gives how many of its bytes the report wrote to, and then how many it has.
#endif

TEST("the report of a stack overflow fits in the stack that is kept for it") {
#if defined(_WIN32)
    Vkm::Test::skip("Windows gives the program no way to look at the stack it keeps");
#else
    constexpr char UNWRITTEN = 0x5a;
    const fs::path library = builtLibrary();
    REQUIRE(pipe(g_used) == 0);
    const pid_t child = forkChild();
    if (child == 0) {
        // The crash comes here after its report. A stack grows down, so what the report left is at the start.
        struct sigaction after{};

        after.sa_handler = [](int) {
            const char* const bytes = static_cast<const char*>(g_kept.ss_sp);
            size_t left = 0;
            while (left < g_kept.ss_size && bytes[left] == UNWRITTEN) ++left;
            const size_t said[2] = {g_kept.ss_size - left, g_kept.ss_size};
            _exit(write(g_used[1], said, sizeof(said)) == sizeof(said) ? 0 : 8);
        };
        after.sa_flags = SA_ONSTACK;
        sigemptyset(&after.sa_mask);
        sigaction(SIGSEGV, &after, nullptr);
        Vkm::Platform::reportCrashes(scratch() / "reports", "a child of the suite");
        DynamicLibrary loaded;
        if (!loaded.load(library)) _exit(6);
        if (sigaltstack(nullptr, &g_kept) != 0 || (g_kept.ss_flags & SS_DISABLE) != 0) _exit(5);
        std::memset(g_kept.ss_sp, UNWRITTEN, g_kept.ss_size);
        _exit(reinterpret_cast<int (*)(int)>(loaded.symbol("vkmFixtureOverflow"))(0));
    }
    close(g_used[1]);
    size_t said[2] = {};
    CHECK(read(g_used[0], said, sizeof(said)) == sizeof(said));
    close(g_used[0]);
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status));
    CHECK(reportIn(scratch() / "reports").find(DEEPER) != std::string::npos);
    CHECK(said[0] > 0);
    CHECK(said[0] < said[1]);
#endif
}

TEST("a crash ends the process with its own signal, and an abort leaves a report too") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    const auto crashes = [&](const fs::path& folder, const char* how) {
        const pid_t child = forkChild();
        if (child == 0) {
            Vkm::Platform::reportCrashes(folder, "a child of the suite");
            DynamicLibrary loaded;
            if (!loaded.load(library)) _exit(6);
            if (std::strcmp(how, "abort") == 0) std::abort();
            reinterpret_cast<void (*)()>(loaded.symbol("vkmFixtureCrash"))();
            _exit(7);
        }
        int status = 0;
        waitpid(child, &status, 0);
        return WIFSIGNALED(status) ? WTERMSIG(status) : -1;
    };

    CHECK(crashes(scratch() / "segv", "segv") == SIGSEGV);
    CHECK(reportIn(scratch() / "segv").find("Crashed: SIGSEGV") != std::string::npos);

    CHECK(crashes(scratch() / "abort", "abort") == SIGABRT);
    CHECK(reportIn(scratch() / "abort").find("Crashed: SIGABRT") != std::string::npos);
#endif
}

TEST("a thread gets its own signal stack back when its crash stack ends") {
#if defined(_WIN32)
    Vkm::Test::skip("a crash stack on Windows is the thread's guarantee, kept for its life");
#else
    // A thread of its own, whose alternate stack the test may change. It uses CHECK and not REQUIRE, because a throw on this thread would end the suite.
    std::thread([] {
        static char s_own[64 * 1024];
        stack_t own{};
        own.ss_sp   = s_own;
        own.ss_size = sizeof(s_own);
        CHECK(sigaltstack(&own, nullptr) == 0);
        {
            const Vkm::Platform::CrashStack kept;
            stack_t now{};
            CHECK(sigaltstack(nullptr, &now) == 0);
            CHECK(now.ss_sp != s_own);
        }
        stack_t after{};
        CHECK(sigaltstack(nullptr, &after) == 0);
        CHECK(after.ss_sp == s_own);
        CHECK(after.ss_size == sizeof(s_own));
        // A sanitizer's runtime would otherwise unmap this one.
        own.ss_flags = SS_DISABLE;
        sigaltstack(&own, nullptr);
    }).join();
#endif
}

TEST("a crash on a second thread waits until the first crash's report is written") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    const pid_t child = forkChild();
    if (child == 0) {
        // A timer ticks every 10 ms on the second crash's thread alone, as a sampling profiler's does, and each tick cuts a wait short.
        struct sigaction tick{};

        tick.sa_handler = [](int) {};
        tick.sa_flags = SA_RESTART;
        sigemptyset(&tick.sa_mask);
        sigaction(SIGALRM, &tick, nullptr);
        sigset_t ticks;
        sigemptyset(&ticks);
        sigaddset(&ticks, SIGALRM);
        pthread_sigmask(SIG_BLOCK, &ticks, nullptr);
        const itimerval every{{0, 10000}, {0, 10000}};
        setitimer(ITIMER_REAL, &every, nullptr);
        Vkm::Platform::reportCrashes(scratch() / "two", "a child of the suite");
        DynamicLibrary loaded;
        if (!loaded.load(library)) _exit(6);
        // A fork does not copy the log's writer thread, and the log writes to a console that nobody reads, so the first crash's report waits for as long as flushAtCrash() allows. The console's pipe is one page, and the lines below overfill it.
        int console[2];
        if (pipe(console) != 0 || fcntl(console[1], F_SETPIPE_SZ, 1) < 0 || dup2(console[1], STDERR_FILENO) < 0) _exit(5);
        Vkm::Log::close();
        if (!Vkm::Log::open(scratch() / "two.log", "VKM-TESTS", Vkm::Log::Level::Info)) _exit(4);
        const std::string padding(100, '.');
        for (size_t line = 0; line < Vkm::Log::QUEUE_BYTES / 2 / 100; ++line) LOG_INFO("%s", padding.c_str());
        std::thread([ticks] {
            pthread_sigmask(SIG_UNBLOCK, &ticks, nullptr);
            WAIT_FOR(mainSleepsIn(SIGSEGV));
            std::abort();
        }).detach();
        reinterpret_cast<void (*)()>(loaded.symbol("vkmFixtureCrash"))();
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
    const std::string report = reportIn(scratch() / "two");
    CHECK(report.find("Crashed: SIGSEGV") != std::string::npos);
    CHECK(report.find("may be missing") != std::string::npos);
    CHECK(report.find("#0 ") != std::string::npos);
#endif
}

TEST("a crash on a second thread waits for as long as the first crash's report goes on") {
#if defined(_WIN32)
    Vkm::Test::skip("the report's writes are the C library's here, which the listener slows down");
#else
    const std::string listener = (Vkm::Platform::executableDir() / VKM_TEST_LISTENER).string();
    const std::string library  = builtLibrary().string();
    const fs::path    folder   = scratch() / "reports";
    const pid_t child = forkChild();
    if (child == 0) {
        execl(listener.c_str(), listener.c_str(), "slow", folder.c_str(), library.c_str(), nullptr);
        _exit(127);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    // The second crash is an abort, which would have ended the process under the report.
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
    const std::string report = reportIn(folder);
    CHECK(report.find("Crashed: SIGSEGV") != std::string::npos);
    CHECK(!frameLine(report, 2).empty());
    CHECK(report.rfind('\n') + 1 == report.size());
#endif
}

TEST("a crash on a second thread goes on when the first crash's report is stuck") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    // A profiler may replace dlclose with one that unloads nothing.
    if (dlsym(RTLD_DEFAULT, "dlclose") != dlsym(RTLD_NEXT, "dlclose")) Vkm::Test::skip("dlclose unloads no library here, as a profiler's does");
    static const fs::path s_folder = scratch() / "stuck";
    static int s_began[2];
    static std::atomic<bool> s_unloading{false};
    const fs::path library = builtLibrary();
    REQUIRE(pipe(s_began) == 0);
    const pid_t child = forkChild();
    if (child == 0) {
        // A timer ticks every 10 ms on the second crash's thread alone, and each tick cuts a wait short. The second crash must still wait its whole time.
        struct sigaction tick{};

        tick.sa_handler = [](int) {};
        tick.sa_flags = SA_RESTART;
        sigemptyset(&tick.sa_mask);
        sigaction(SIGALRM, &tick, nullptr);
        Vkm::Platform::reportCrashes(s_folder, "a child of the suite");
        DynamicLibrary loaded;
        if (!loaded.load(library)) _exit(6);
        // The unload holds the loader's lock, which the first crash's report needs. Once that report is there, the second crash comes.
        const auto meanwhile = [] {
            s_unloading.store(true);
            WAIT_FOR(!fs::is_empty(s_folder));
            const Clock::time_point now = Clock::now();
            if (write(s_began[1], &now, sizeof(now)) != sizeof(now)) _exit(8);
        };
        reinterpret_cast<void (*)(void (*)())>(loaded.symbol("vkmFixtureCrashAtUnload"))(meanwhile);
        // The first crash. Its thread starts with the ticks blocked.
        sigset_t ticks;
        sigemptyset(&ticks);
        sigaddset(&ticks, SIGALRM);
        pthread_sigmask(SIG_BLOCK, &ticks, nullptr);
        std::thread([] {
            WAIT_FOR(s_unloading.load());
            std::abort();
        }).detach();
        pthread_sigmask(SIG_UNBLOCK, &ticks, nullptr);
        const itimerval every{{0, 10000}, {0, 10000}};
        setitimer(ITIMER_REAL, &every, nullptr);
        loaded.unload();
        _exit(7);
    }
    close(s_began[1]);
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    const Clock::time_point ended = Clock::now();
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
    Clock::time_point began;
    REQUIRE(read(s_began[0], &began, sizeof(began)) == sizeof(began));
    close(s_began[0]);
    CHECK(ended - began >= Vkm::Log::CRASH_WAIT);
    // The first crash's report is stuck while it reads the stack, and still says what crashed.
    const std::string report = reportIn(s_folder);
    CHECK(report.find("Crashed: SIGABRT") != std::string::npos);
    CHECK(report.find("#1 ") == std::string::npos);
#endif
}

TEST("a crash or an abort is passed on, once, to the handler installed before") {
    const fs::path library = builtLibrary();
    const std::vector<std::vector<std::string>> ways = {
        {"crash", (scratch() / "crashed").string(), library.string(), "vkmFixtureCrash", "handed"},
        {"abort", (scratch() / "aborted").string(), "handed"},
    };
    for (const std::vector<std::string>& arguments : ways) {
        ChildProcess child;
        REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, arguments));
        runToExit(child);
        REQUIRE(!child.running());
        CHECK(child.exitCode() != 0);
        CHECK(child.answer() == "handed on\n");
        CHECK(reportIn(arguments[1]).find("Crashed: ") != std::string::npos);
    }
}

TEST("the stack in an abort's report leaves out the frames of the crash handler") {
    const fs::path folder = scratch() / "aborted";
    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"abort", folder.string()}));
    runToExit(child);
    REQUIRE(!child.running());
    CHECK(child.exitCode() != 0);

    const std::string report = reportIn(folder);
    CHECK(report.rfind("The suite's listener, aborting\n", 0) == 0);
#if defined(_WIN32)
    CHECK(report.find("Crashed: abort()") != std::string::npos);
#else
    CHECK(report.find("Crashed: SIGABRT") != std::string::npos);
#endif
    // The signal is raised in the C runtime, which called abort's handler. The listener, whose handler wrote the report, must be below that.
    for (size_t index = 0; index < 2; ++index) {
        const std::string line = frameLine(report, index);
        CHECK(!line.empty());
        CHECK(line.find(VKM_TEST_LISTENER) == std::string::npos);
        CHECK(line.find(" in no module") == std::string::npos);
    }
}

TEST("the handler installed before gets a fault with the memory address that the system gave") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    const pid_t child = forkChild();
    if (child == 0) {
        struct sigaction before{};
        before.sa_sigaction = [](int, siginfo_t* info, void*) {
            _exit(info->si_code > 0 && !info->si_addr ? 3 : 4);
        };
        sigemptyset(&before.sa_mask);
        before.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &before, nullptr);
        Vkm::Platform::reportCrashes(scratch() / "handed", "a child of the suite");
        DynamicLibrary loaded;
        if (!loaded.load(library)) _exit(6);
        reinterpret_cast<void (*)()>(loaded.symbol("vkmFixtureCrash"))();
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 3);
    CHECK(reportIn(scratch() / "handed").find("Crashed: SIGSEGV") != std::string::npos);
#endif
}

TEST("a crash report starts at the exact instruction that crashed") {
#if !defined(__linux__) || !defined(__x86_64__)
    Vkm::Test::skip("the context's instruction pointer is read here as x86-64's on Linux");
#else
    // Loaded before the fork, so it has the same addresses in the child.
    DynamicLibrary loaded;
    REQUIRE(loaded.load(builtLibrary()));
    int stopped[2];
    REQUIRE(pipe(stopped) == 0);
    const pid_t child = forkChild();
    if (child == 0) {
        if (dup2(stopped[1], STDOUT_FILENO) < 0) _exit(5);
        struct sigaction before{};

        // Sends back the address where the fault stopped, from the context the system gave.
        before.sa_sigaction = [](int, siginfo_t*, void* context) {
            const greg_t at = static_cast<const ucontext_t*>(context)->uc_mcontext.gregs[REG_RIP];
            _exit(write(STDOUT_FILENO, &at, sizeof at) == static_cast<ssize_t>(sizeof at) ? 3 : 4);
        };
        sigemptyset(&before.sa_mask);
        before.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &before, nullptr);
        Vkm::Platform::reportCrashes(scratch() / "exact", "a child of the suite");
        reinterpret_cast<void (*)()>(loaded.symbol("vkmFixtureCrash"))();
        _exit(7);
    }
    close(stopped[1]);
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    REQUIRE(WEXITSTATUS(status) == 3);
    greg_t at = 0;
    const bool answered = read(stopped[0], &at, sizeof at) == static_cast<ssize_t>(sizeof at);
    close(stopped[0]);
    REQUIRE(answered);
    // The address in the library's own file: the symbol's, plus how far into the function the fault stopped.
    const uintptr_t symbol = reinterpret_cast<uintptr_t>(loaded.symbol("vkmFixtureCrash"));
    const auto top = frameAddress(reportIn(scratch() / "exact"), 0);
    REQUIRE(top.has_value());
    CHECK(*top == inModule(loaded, "vkmFixtureCrash") + (static_cast<uintptr_t>(at) - symbol));
#endif
}

TEST("a crash signal that a process sent is reported without a memory address") {
#if defined(_WIN32)
    Vkm::Test::skip("a signal a process sends is POSIX's");
#else
    const pid_t child = forkChild();
    if (child == 0) {
        Vkm::Platform::reportCrashes(scratch() / "sent", "a child of the suite");
        kill(getpid(), SIGSEGV);
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
    const std::string report = reportIn(scratch() / "sent");
    CHECK(report.find("Crashed: SIGSEGV (memory it may not reach)\n") != std::string::npos);
#endif
}

TEST("a crash signal that a process sent is passed on to the handler installed before") {
#if defined(_WIN32)
    Vkm::Test::skip("a signal a process sends is POSIX's");
#else
    const pid_t child = forkChild();
    if (child == 0) {
        struct sigaction before{};

        before.sa_sigaction = [](int, siginfo_t* info, void*) { _exit(info->si_code <= 0 ? 3 : 4); };
        sigemptyset(&before.sa_mask);
        before.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &before, nullptr);
        Vkm::Platform::reportCrashes(scratch() / "sent-handed", "a child of the suite");
        kill(getpid(), SIGSEGV);
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 3);
    CHECK(reportIn(scratch() / "sent-handed").find("Crashed: SIGSEGV") != std::string::npos);
#endif
}

TEST("a fault that the system gives no address for is reported without one") {
#if !defined(__linux__) || !defined(__x86_64__)
    Vkm::Test::skip("a general-protection fault's SI_KERNEL is Linux's on x86-64");
#else
    const fs::path library = builtLibrary();
    const pid_t child = forkChild();
    if (child == 0) {
        Vkm::Platform::reportCrashes(scratch() / "wild", "a child of the suite");
        DynamicLibrary loaded;
        if (!loaded.load(library)) _exit(6);
        reinterpret_cast<void (*)()>(loaded.symbol("vkmFixtureCrashWild"))();
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
    const std::string report = reportIn(scratch() / "wild");
    CHECK(report.find("Crashed: SIGSEGV (memory it may not reach)\n") != std::string::npos);
#endif
}

TEST("a crash report goes to the folder it was given, even after the working folder changed") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    fs::create_directories(scratch() / "moved");
    const pid_t child = forkChild();
    if (child == 0) {
        fs::current_path(scratch());
        Vkm::Platform::reportCrashes("relative", "a child of the suite");
        fs::current_path(scratch() / "moved");
        kill(getpid(), SIGSEGV);
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(reportIn(scratch() / "relative").find("Crashed: SIGSEGV") != std::string::npos);
#endif
}

TEST("a report folder can be as deep as a path with a report's name in it allows") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    // The longest path Linux opens must hold the folder, a separator, crash-<date>-<time>-<a 64-bit id>.txt and the path's end.
    const size_t name    = std::string("crash-20261209-120000-").size() + 20 + std::string(".txt").size();
    const size_t longest = PATH_MAX - 1 - name - 1;
    for (const size_t length : {longest, longest + 1}) {
        fs::path folder = scratch() / std::to_string(length);
        while (folder.string().size() + 102 < length) folder /= std::string(100, 'f');
        folder /= std::string(length - folder.string().size() - 1, 'g');
        REQUIRE(folder.string().size() == length);
        const pid_t child = forkChild();
        if (child == 0) {
            Vkm::Platform::reportCrashes(folder, "a child of the suite");
            kill(getpid(), SIGSEGV);
            _exit(7);
        }
        int status = 0;
        REQUIRE(waitpid(child, &status, 0) == child);
        REQUIRE(WIFSIGNALED(status));
        CHECK((reportIn(folder).find("Crashed: SIGSEGV") != std::string::npos) == (length == longest));
    }
    CHECK(Vkm::Test::countInLog("its path leaves a report's name no room") == 1);
#endif
}

TEST("a crash report keeps all that it is told about the program") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    const std::string about(1 << 20, 'a');
    const pid_t child = forkChild();
    if (child == 0) {
        Vkm::Platform::reportCrashes(scratch() / "reports", about);
        kill(getpid(), SIGSEGV);
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(reportIn(scratch() / "reports").rfind(about + "\nCrashed: SIGSEGV", 0) == 0);
#endif
}

TEST("reportCrashes() refuses a second call") {
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        Vkm::Platform::reportCrashes(scratch() / "first", "a child of the suite");
        Vkm::Platform::reportCrashes(scratch() / "second", "a child of the suite");
    });
    CHECK(ended == (Vkm::Log::ASSERTS ? Vkm::Test::Ended::Stopped : Vkm::Test::Ended::Returned));
    if (!Vkm::Log::ASSERTS) CHECK(Vkm::Test::countInLog("reportCrashes called a second time") == 1);
    CHECK(!fs::exists(scratch() / "second"));
}

TEST("a line logged before a crash is in the log after it") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    const pid_t child = forkChild();
    if (child == 0) {
        // A fork does not copy the log's writer thread, and the log writes to a console that is read only once the crash waits for it, so the line reaches the file only if it does. The console's pipe is one page, and the lines below overfill it.
        int console[2];
        if (pipe(console) != 0 || fcntl(console[1], F_SETPIPE_SZ, 1) < 0 || dup2(console[1], STDERR_FILENO) < 0) _exit(5);
        std::thread([drained = console[0]] {
            WAIT_FOR(mainSleepsIn(SIGABRT));
            char bytes[4096];
            while (read(drained, bytes, sizeof(bytes)) > 0) {}
        }).detach();
        Vkm::Log::close();
        if (!Vkm::Log::open(scratch() / "late.log", "VKM-TESTS", Vkm::Log::Level::Info)) _exit(4);
        Vkm::Platform::reportCrashes(scratch() / "reports", "a child of the suite");
        const std::string padding(100, '.');
        for (size_t line = 0; line < Vkm::Log::QUEUE_BYTES / 2 / 100; ++line) LOG_INFO("%s", padding.c_str());
        LOG_INFO("The last line before the crash");
        std::abort();
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status));
    const std::string log = Vkm::Test::readText(scratch() / "late.log");
    CHECK(log.find("The last line before the crash") != std::string::npos);
    CHECK(reportIn(scratch() / "reports").find("may be missing") == std::string::npos);
#endif
}

TEST("showFailure() writes its message to standard error where something reads it, and shows no box that would wait") {
    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"fail"}));
    const std::string output = runToExit(child);
    CHECK(child.exitCode() == 3);
    // Not to the line's end, which Windows writes as \r\n.
    CHECK(output.find("The listener stops: the suite asked it to fail") != std::string::npos);
}
