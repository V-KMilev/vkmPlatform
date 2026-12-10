// Processes: a child program, a dynamic library and its copy, a file's claim, this process's folders and its stop, a crash's report and a failure's message.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <atomic>
    #include <climits>
    #include <cstddef>
    #include <dlfcn.h>
    #include <fcntl.h>
    #include <fstream>
    #include <iterator>
    #include <link.h>
    #include <linux/filter.h>
    #include <linux/seccomp.h>
    #include <poll.h>
    #include <pthread.h>
    #include <signal.h>
    #include <sys/prctl.h>
    #include <sys/resource.h>
    #include <sys/stat.h>
    #include <sys/syscall.h>
    #include <sys/time.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"
#include "vkm_log/log_file.h"
#include "vkm_log/logger.h"

#include "vkm_platform/detail/crash_stack.h"
#include "vkm_platform/detail/stop_event.h"
#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/discrete_gpu.h"
#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/failure.h"
#include "vkm_platform/process/file_lock.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

#include "tests/within.h"

// As every executable that draws writes it: nothing here, the two exports on Windows.
VKM_PLATFORM_PREFER_DISCRETE_GPU()

namespace {

namespace fs = std::filesystem;

using Vkm::Platform::ChildProcess;
using Vkm::Platform::DynamicLibrary;
using Vkm::Platform::FileLock;
using Vkm::Test::scratch;

using Answer = int (*)();

fs::path builtLibrary() {
    // Copied into this test's folder, so what is done to it is the test's own.
    const fs::path built = scratch() / "bin" / VKM_TEST_MODULE;
    fs::create_directories(built.parent_path());
    fs::copy_file(
        Vkm::Platform::executableDir() / VKM_TEST_MODULE,
        built,
        fs::copy_options::overwrite_existing
    );
    return built;
}

// A copy of one of the suite's files in a tree past MAX_PATH, made for it and removed with it. On Windows each name is given in its \\?\ form, which the system takes past MAX_PATH where long paths are off: libstdc++'s filesystem adds none, and its remove_all never ends on such a tree. What the test then asks of the library is the library's to handle.
class DeepCopy final {
    public:
        DeepCopy(const fs::path& file, const fs::path& folder) : m_copy(folder / file.filename()) {
            fs::path made = folder.root_path();
            for (const fs::path& name : folder.relative_path()) {
                made /= name;
                if (isFolder(made)) continue;
#if defined(_WIN32)
                REQUIRE(CreateDirectoryW(longForm(made).c_str(), nullptr));
#else
                REQUIRE(fs::create_directory(made));
#endif
                m_made.push_back(made);
            }
#if defined(_WIN32)
            REQUIRE(CopyFileW(longForm(file).c_str(), longForm(m_copy).c_str(), TRUE));
#else
            fs::copy_file(file, m_copy);
#endif
        }

        ~DeepCopy() {
#if defined(_WIN32)
            DeleteFileW(longForm(m_copy).c_str());
            for (auto folder = m_made.rbegin(); folder != m_made.rend(); ++folder) RemoveDirectoryW(longForm(*folder).c_str());
#else
            std::error_code error;
            fs::remove(m_copy, error);
            for (auto folder = m_made.rbegin(); folder != m_made.rend(); ++folder) fs::remove(*folder, error);
#endif
        }

        DeepCopy(const DeepCopy& other) = delete;
        DeepCopy& operator=(const DeepCopy& other) = delete;

        DeepCopy(DeepCopy && other) = delete;
        DeepCopy& operator=(DeepCopy && other) = delete;

    public:
        const fs::path& path() const { return m_copy; }

    private:
#if defined(_WIN32)
        static std::wstring longForm(const fs::path& at) { return L"\\\\?\\" + fs::path(at).make_preferred().wstring(); }

        static bool isFolder(const fs::path& at) {
            const DWORD attributes = GetFileAttributesW(longForm(at).c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
        }
#else
        static bool isFolder(const fs::path& at) { return fs::is_directory(at); }
#endif

    private:
        fs::path              m_copy;  ///< The copy, in the tree's deepest folder.
        std::vector<fs::path> m_made;  ///< The folders made for it, the outermost first.
};

unsigned long processId() {
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

int answerOf(const DynamicLibrary& library) {
    const auto answer = reinterpret_cast<Answer>(library.symbol("vkmFixtureAnswer"));
    return answer ? answer() : -1;
}

std::vector<std::string> namesIn(const fs::path& folder) {
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder)) {
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::string outputUntil(ChildProcess& child, const std::string& text) {
    std::string output;
    within([&] {
        output += child.takeOutput();
        return !child.running() || output.find(text) != std::string::npos;
    });
    return output + child.takeOutput();
}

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

/// Where the fixture library's function @p symbol ends, as inModule names addresses: by its size on Linux; on Windows, which keeps no size, where the next function the library exports starts, or UINTPTR_MAX past the last.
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

/// The note a report ends with where its stack goes deeper than it reads, and the one where its text is cut.
const std::string DEEPER = "The stack goes on below: a report reads its top 64 frames.\n";
const std::string CUT    = "The report is cut here: it holds 32 KiB of text.\n";

#if !defined(_WIN32)
std::ptrdiff_t descriptorCount() {
    return std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator());
}
#endif

std::string runToExit(ChildProcess& child) {
    std::string output;
    within([&] {
        output += child.takeOutput();
        return !child.running();
    });
    return output + child.takeOutput();
}

// What a read of the listener's flood holds besides its 'x's, for a failure to show: its size, and where each other run starts and what it says.
std::string besidesFlood(const std::string& read) {
    std::string said = std::to_string(read.size()) + " bytes read";
    size_t at = read.find_first_not_of('x');
    for (int runs = 0; at != std::string::npos && runs < 8; ++runs) {
        const size_t end = std::min(read.find('x', at), read.size());
        said += "; at " + std::to_string(at) + ": \"";
        for (const char c : read.substr(at, std::min<size_t>(end - at, 64))) {
            said += c == '\n' ? std::string("\\n") : c == '\r' ? std::string("\\r") : std::string(1, c);
        }
        said += "\"";
        at = read.find_first_not_of('x', end);
    }
    return said + (at == std::string::npos ? "" : "; and more");
}

std::string withoutReturns(std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

// Whether a program started holds none of this process's handles: a pipe this process left inheritable has no writer once this process closes its end, unless the program holds one.
bool inheritsNone() {
    ChildProcess child;
#if defined(_WIN32)
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readEnd  = nullptr;
    HANDLE writeEnd = nullptr;
    REQUIRE(CreatePipe(&readEnd, &writeEnd, &inheritable, 0));
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {}));
    CHECK(outputUntil(child, "started").find("started") != std::string::npos);
    CloseHandle(writeEnd);
    const bool peeked = PeekNamedPipe(readEnd, nullptr, 0, nullptr, nullptr, nullptr);
    const bool ended  = !peeked && GetLastError() == ERROR_BROKEN_PIPE;
    CloseHandle(readEnd);
#else
    int ends[2];
    REQUIRE(pipe(ends) == 0);
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {}));
    CHECK(outputUntil(child, "started").find("started") != std::string::npos);
    close(ends[1]);
    pollfd heard{ends[0], POLLIN, 0};
    const bool ended = poll(&heard, 1, 0) == 1 && (heard.revents & POLLHUP) != 0;
    close(ends[0]);
#endif
    child.stop();
    return ended;
}

} // namespace

TEST("a child program is heard, reports its exit code and can be stopped") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    ChildProcess child;
    CHECK(child.exitCode() == -1);
    REQUIRE(child.start("/bin/sh", {"-c", "echo out; echo err >&2; exit 3"}));
    const std::string said = runToExit(child);
    CHECK(!child.running());
    CHECK(said == "err\n");
    CHECK(child.answer() == "out\n");
    CHECK(child.exitCode() == 3);

    // One that would run a minute, stopped with what it started.
    const fs::path started   = scratch() / "started";
    const std::string script = "sleep 60 & echo $! > \"$0\"; sleep 60; echo never";
    REQUIRE(child.start("/bin/sh", {"-c", script, started.string()}));
    CHECK(child.running());
    within([&] { return !Vkm::Test::readText(started).empty(); });
    const pid_t below = static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str()));
    REQUIRE(below > 0);
    const auto before = std::chrono::steady_clock::now();
    child.stop();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(10));
    CHECK(!child.running());
    CHECK(child.exitCode() == -1);
    CHECK(child.answer().find("never") == std::string::npos);
    const bool gone = within([&] { return ::kill(below, 0) != 0; });
    CHECK(gone);
#endif
}

TEST("a child program's errors are read as they come, and its output apart, whole, as its answer once it has exited") {
    // Given "both", the listener answers and says by turns, and once the file is there, does so once more and ends.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path go       = scratch() / "go";
    ChildProcess child;
    REQUIRE(child.start(listener, {"both", go.string()}));
    std::string said = outputUntil(child, "said 2");
    REQUIRE(said.find("said 2") != std::string::npos);
    REQUIRE(child.running());
    CHECK(child.answer().empty());

    Vkm::Test::writeText(go, "go");
    said += runToExit(child);
    CHECK(!child.running());
    CHECK(child.exitCode() == 0);
    CHECK(withoutReturns(said) == "said 1\nsaid 2\nsaid 3\n");
    CHECK(withoutReturns(child.answer()) == "answer 1\nanswer 2\nanswer 3\n");
}

TEST("a program that cannot start does not run, and says why as the system does") {
#if defined(_WIN32)
    const int notFound = ERROR_FILE_NOT_FOUND;
#else
    const int notFound = ENOENT;
#endif
    ChildProcess missing;
    CHECK(!missing.start(scratch() / "no such program", {}));
    CHECK(!missing.running());
    CHECK(missing.exitCode() == -1);
    CHECK(missing.takeOutput().find(std::system_category().message(notFound)) != std::string::npos);
}

TEST("stop ends what a child started that outlives its asking, though the program itself ended at once") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    // The program ends when asked; what it started does not hear the asking.
    ChildProcess child;
    const fs::path started   = scratch() / "started";
    const std::string script = "(trap '' TERM; exec sleep 60) & echo $! > \"$0\"; wait";
    REQUIRE(child.start("/bin/sh", {"-c", script, started.string()}));
    within([&] { return !Vkm::Test::readText(started).empty(); });
    const pid_t below = static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str()));
    REQUIRE(below > 0);
    child.stop();
    CHECK(!child.running());
    const bool gone = within([&] { return ::kill(below, 0) != 0; });
    CHECK(gone);
    if (!gone) ::kill(below, SIGKILL);
#endif
}

TEST("stop ends what a program started, though the program had exited by itself") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    ChildProcess child;
    const fs::path started   = scratch() / "started";
    const std::string script = "sleep 60 & echo $! > \"$0\"";
    REQUIRE(child.start("/bin/sh", {"-c", script, started.string()}));
    runToExit(child);
    REQUIRE(!child.running());
    const pid_t below = static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str()));
    REQUIRE(below > 0);
    // Asked, sleep ends at once: ended two seconds on instead, it was never asked.
    const auto before = std::chrono::steady_clock::now();
    child.stop();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(1));
    CHECK(child.exitCode() == 0);
    const bool gone = within([&] { return ::kill(below, 0) != 0; });
    CHECK(gone);
    if (!gone) ::kill(below, SIGKILL);
#endif
}

TEST("a program that cannot have its pipe does not start, and says why") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // No descriptor left to open, so the first pipe fails.
        const int lowest = dup(STDIN_FILENO);
        close(lowest);
        const rlimit none{static_cast<rlim_t>(lowest), static_cast<rlim_t>(lowest)};
        REQUIRE(setrlimit(RLIMIT_NOFILE, &none) == 0);
        ChildProcess child;
        CHECK(!child.start("/bin/true", {}));
        CHECK(child.takeOutput().find(std::strerror(EMFILE)) != std::string::npos);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a program that cannot be forked does not start, says why, and keeps no pipe open") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    if (geteuid() == 0) Vkm::Test::skip("the limit on a user's processes holds no root");
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        const std::ptrdiff_t before = descriptorCount();
        // No process more for this user, so fork() is refused.
        const rlimit none{0, 0};
        REQUIRE(setrlimit(RLIMIT_NPROC, &none) == 0);
        ChildProcess child;
        const std::string why = std::string("could not start /bin/true: ") + std::strerror(EAGAIN) + "\n";
        CHECK(!child.start("/bin/true", {}));
        CHECK(child.takeOutput() == why);
        CHECK(descriptorCount() == before);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a program whose pipes take the last descriptors does not start, and says why") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // Room for the pipes' six ends and nothing more, so the child has none for its input.
        int ends[6] = {};
        for (int& end : ends) end = dup(STDIN_FILENO);
        const int highest = *std::max_element(std::begin(ends), std::end(ends));
        for (const int end : ends) close(end);
        const rlimit room{static_cast<rlim_t>(highest + 1), static_cast<rlim_t>(highest + 1)};
        REQUIRE(setrlimit(RLIMIT_NOFILE, &room) == 0);
        ChildProcess child;
        const std::string why = std::string("could not start /bin/true: ") + std::strerror(EMFILE) + "\n";
        CHECK(!child.start("/bin/true", {}));
        CHECK(child.takeOutput() == why);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a program no thread can be started to read is ended, and does not start, and says why") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        const auto pages = [] {
            std::ifstream statm("/proc/self/statm");
            rlim_t size = 0;
            statm >> size;
            return size;
        };
        // The stacks of the threads the fork left behind are kept for new threads: taken by these until the end, so the next thread needs one of its own.
        std::atomic<bool>        done{false};
        std::vector<std::thread> holding;
        for (const rlim_t before = pages(); pages() == before;) {
            holding.emplace_back([&] { within([&] { return done.load(); }); });
        }
        // Room for the program, which fork() does not count, but not for that stack: half the stack a thread is given, whatever this system gives one.
        pthread_attr_t given;
        size_t         stack = 0;
        REQUIRE(pthread_getattr_default_np(&given) == 0);
        REQUIRE(pthread_attr_getstacksize(&given, &stack) == 0);
        pthread_attr_destroy(&given);
        const rlim_t room = pages() * static_cast<rlim_t>(sysconf(_SC_PAGESIZE)) + stack / 2;
        const rlimit held{room, room};
        const std::ptrdiff_t before = descriptorCount();
        REQUIRE(setrlimit(RLIMIT_AS, &held) == 0);
        ChildProcess child;
        // Ended, not waited for to its end half a minute on, and its pipes closed.
        const auto began = std::chrono::steady_clock::now();
        CHECK(!child.start("/bin/sleep", {"30"}));
        CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(10));
        CHECK(!child.running());
        CHECK(descriptorCount() == before);
        CHECK(child.takeOutput().find("no thread to read it") != std::string::npos);
        done = true;
        for (std::thread& thread : holding) thread.join();
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a program named by a relative path is found from this process's working folder, whatever it runs in") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path relative = fs::relative(listener, fs::current_path());
    // Given "leave", it starts a copy of itself by its argv[0] from scratch(), which writes the file.
    const fs::path finished = scratch() / "finished.txt";
    ChildProcess child;
    REQUIRE(child.start(relative, {"leave", finished.string()}, scratch()));
    CHECK(outputUntil(child, "started").find("started") != std::string::npos);
    within([&] { return !Vkm::Test::readText(finished).empty(); });
    CHECK(Vkm::Test::readText(finished) == "finished");
    child.stop();

#if defined(_WIN32)
    // A batch file too, which cmd.exe would otherwise look for from the folder it runs in.
    const fs::path batch = scratch() / "sub" / "hello.bat";
    Vkm::Test::writeText(batch, "@echo hello\r\n");
    fs::create_directories(scratch() / "elsewhere");
    REQUIRE(child.start(fs::relative(batch, fs::current_path()), {}, scratch() / "elsewhere"));
    runToExit(child);
    CHECK(child.answer().find("hello") != std::string::npos);
#endif
}

TEST("a program named bare is found in this process's working folder alone, not beside this executable nor by a search") {
    ChildProcess child;
    const fs::path before = fs::current_path();
    fs::current_path(scratch());
    // Beside the suite, where a search by name looks first on Windows, but not here.
    const bool startedFromAfar = child.start(VKM_TEST_LISTENER, {"where"});
    child.stop();
    fs::current_path(Vkm::Platform::executableDir());
    const bool startedHere = child.start(VKM_TEST_LISTENER, {"where"});
    if (startedHere) runToExit(child);
    fs::current_path(before);
    CHECK(!startedFromAfar);
    CHECK(startedHere);
    CHECK(child.answer().find(Vkm::Platform::executableDir().filename().string()) != std::string::npos);
}

TEST("a program is seen to exit while what it started holds its output") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    ChildProcess child;
#if defined(_WIN32)
    // start /b gives what it starts the batch file's output: here a listener, deaf for ten seconds.
    const fs::path batch = scratch() / "leave.bat";
    Vkm::Test::writeText(batch, "@start /b \"\" \"" + listener.string() + "\" deaf\r\n@exit /b 3\r\n");
    REQUIRE(child.start(batch, {}));
#else
    REQUIRE(child.start("/bin/sh", {"-c", "sleep 10 & exit 3"}));
#endif
    runToExit(child);
    CHECK(!child.running());
    CHECK(child.exitCode() == 3);

    // What it leaves behind writes on to both pipes without a pause: once the program has exited, what each pipe held then is read, not all the leftover goes on to write. Three times, as a reader that drains until a pipe runs dry may stop short by chance.
    for (int run = 0; run < 3; ++run) {
        REQUIRE(child.start(listener, {"spill"}));
        const std::string said = runToExit(child);
        CHECK(!child.running());
        CHECK(child.exitCode() == 4);
        // Where "exiting" is missing, what was read says how far the reads came: short of it, or past where it would be.
        const std::string answer = child.answer();
        const std::pair<const char*, const std::string*> reads[] = {{"its errors", &said}, {"its answer", &answer}};
        for (const auto& [pipe, read] : reads) {
            const size_t exiting = read->find("exiting");
            if (exiting == std::string::npos) {
                Vkm::Test::fail(__FILE__, __LINE__, "run " + std::to_string(run + 1) + ": no \"exiting\" in " + pipe + ": " + besidesFlood(*read));
                continue;
            }
            CHECK(read->size() - exiting < (4u << 20));
        }
    }
    child.stop();
}

TEST("stop asks a program that asks whether it should stop before it ends it, and ends one that never asks at once") {
    // The listener (fixture/listener.cpp) says when it has started and when it is asked.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    ChildProcess child;
    REQUIRE(child.start(listener, {}));
    std::string output = outputUntil(child, "started");
    REQUIRE(output.find("started") != std::string::npos);
    auto before = std::chrono::steady_clock::now();
    child.stop();
    output += child.takeOutput();
    CHECK(output.find("asked to stop") != std::string::npos);
    // Asked, so it ended before stop's two seconds ran out, and with an exit code of its own, which a stop does not report.
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
    CHECK(!child.running());
    CHECK(child.exitCode() == -1);

    REQUIRE(child.start(listener, {"deaf"}));
    REQUIRE(outputUntil(child, "started").find("started") != std::string::npos);
    before = std::chrono::steady_clock::now();
    child.stop();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(1));
    CHECK(!child.running());
    CHECK(child.takeOutput().find("asked to stop") == std::string::npos);
}

TEST("stop gives what an asked program started its two seconds to end by itself, though the program left at once") {
    // Given "leave", the listener first starts a copy of itself that hears no asking and, a second on, writes "finished".
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path finished = scratch() / "finished";
    ChildProcess child;
    REQUIRE(child.start(listener, {"leave", finished.string()}));
    REQUIRE(outputUntil(child, "started").find("started") != std::string::npos);
    child.stop();
    CHECK(child.takeOutput().find("asked to stop") != std::string::npos);
    CHECK(Vkm::Test::readText(finished) == "finished");
}

TEST("stop asks what a program left behind, though the program had exited by itself") {
    // Given "hand", the listener starts a copy of itself that listens, and exits once it does.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path heard    = scratch() / "heard";
    ChildProcess child;
    REQUIRE(child.start(listener, {"hand", heard.string()}));
    runToExit(child);
    REQUIRE(!child.running());
    REQUIRE(Vkm::Test::readText(heard) == "listening");
    const auto before = std::chrono::steady_clock::now();
    child.stop();
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
    CHECK(Vkm::Test::readText(heard) == "asked");
    CHECK(child.exitCode() == 0);
}

TEST("a child program is asked to stop when the process that started it dies") {
#if defined(_WIN32)
    Vkm::Test::skip("a program is held here by its job, which the system ends with this process");
#else
    const fs::path pidFile = scratch() / "pid";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        ChildProcess child;
        const std::string script = "echo $$ > \"$0\"; exec sleep 30";
        if (!child.start("/bin/sh", {"-c", script, pidFile.string()})) return;
        within([&] { return !Vkm::Test::readText(pidFile).empty(); });
        std::abort();
    });
    REQUIRE(ended == Vkm::Test::Ended::Stopped);
    const pid_t program = static_cast<pid_t>(std::atoi(Vkm::Test::readText(pidFile).c_str()));
    REQUIRE(program > 0);
    const bool gone = within([&] { return ::kill(program, 0) != 0; });
    if (!gone) ::kill(program, SIGKILL);
    CHECK(gone);
#endif
}

TEST("a program started where SIGTERM is ignored or blocked still hears stop() ask, by the system's default") {
#if defined(_WIN32)
    Vkm::Test::skip("asking is SIGTERM on Linux");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // Both pass through exec: unreset, the program would never hear the asking, and be ended two seconds on.
        std::signal(SIGTERM, SIG_IGN);
        sigset_t term;
        sigemptyset(&term);
        sigaddset(&term, SIGTERM);
        REQUIRE(sigprocmask(SIG_BLOCK, &term, nullptr) == 0);
        ChildProcess child;
        REQUIRE(child.start("/bin/sleep", {"30"}));
        const auto before = std::chrono::steady_clock::now();
        child.stop();
        CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(1));
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a program starts with no signal blocked and SIGPIPE at its default, whatever this process does with them") {
#if defined(_WIN32)
    Vkm::Test::skip("signals are POSIX's");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // Both pass through exec: a host that ignores SIGPIPE, as a server does, and blocks a signal on the thread that starts the program.
        std::signal(SIGPIPE, SIG_IGN);
        sigset_t blocked;
        sigemptyset(&blocked);
        sigaddset(&blocked, SIGUSR1);
        REQUIRE(sigprocmask(SIG_BLOCK, &blocked, nullptr) == 0);
        ChildProcess child;
        REQUIRE(child.start("/bin/cat", {"/proc/self/status"}));
        runToExit(child);
        // Each a mask in hex, signal n its bit n - 1.
        const std::string answer = child.answer();
        const auto mask = [&](const std::string& field) {
            const size_t at = answer.find(field + ":");
            return at == std::string::npos ? ~0ull : std::strtoull(answer.c_str() + at + field.size() + 1, nullptr, 16);
        };
        CHECK(mask("SigBlk") == 0);
        CHECK((mask("SigIgn") & (1ull << (SIGPIPE - 1))) == 0);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a child program inherits none of this process's handles but its own three, though this process left one inheritable") {
    CHECK(inheritsNone());
}

TEST("a child program inherits none of this process's descriptors where the kernel's close_range cannot mark them, as before Linux 5.11") {
#if !defined(SYS_close_range)
    Vkm::Test::skip("close_range is Linux's, and these headers must name it");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // Refused as such a kernel refuses it, here and in the fork that starts the program.
        sock_filter refuse[] = {
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_close_range, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        const sock_fprog filter{static_cast<unsigned short>(std::size(refuse)), refuse};
        REQUIRE(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
        REQUIRE(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0);
        const bool refused = syscall(SYS_close_range, 3u, 2u, 0u) == -1 && errno == ENOSYS;
        REQUIRE(refused);
        CHECK(inheritsNone());
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a child program inherits no claim, so a claim ends with its process though the program outlives it") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    const fs::path path    = scratch() / "claim";
    const fs::path pidFile = scratch() / "pid";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        const FileLock held(path);
        ChildProcess child;
        // Deaf to the SIGTERM this process's end sends it, so it outlives the claim's process.
        const std::string script = "trap '' TERM; echo $$ > \"$0\"; exec sleep 30";
        if (!held.held() || !child.start("/bin/sh", {"-c", script, pidFile.string()})) return;
        within([&] { return !Vkm::Test::readText(pidFile).empty(); });
        std::abort();
    });
    REQUIRE(ended == Vkm::Test::Ended::Stopped);
    const pid_t program = static_cast<pid_t>(std::atoi(Vkm::Test::readText(pidFile).c_str()));
    REQUIRE(program > 0);
    const bool taken = FileLock(path).held();
    ::kill(program, SIGKILL);
    CHECK(taken);
#endif
}

TEST("a child program runs in the folder it is given, each argument whole") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    fs::create_directories(scratch() / "work");
    ChildProcess child;
    const std::vector<std::string> args = {"-c", "pwd; printf '[%s]' \"$0\" \"$1\"", "two words", "*"};
    REQUIRE(child.start("/bin/sh", args, scratch() / "work"));
    runToExit(child);
    const std::string output = child.answer();
    CHECK(output.find(fs::weakly_canonical(scratch() / "work").string() + "\n") != std::string::npos);
    CHECK(output.find("[two words][*]") != std::string::npos);
    CHECK(child.exitCode() == 0);
#endif
}

TEST("a program given a folder that is not there does not start, and says why") {
    const fs::path nowhere = scratch() / "nowhere";
    ChildProcess child;
    CHECK(!child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"where"}, nowhere));
    CHECK(!child.running());
    const std::string output = child.takeOutput();
    CHECK(output.find(" in " + nowhere.string() + ": ") != std::string::npos);
#if !defined(_WIN32)
    CHECK(output.find(std::strerror(ENOENT)) != std::string::npos);
#endif
}

TEST("a program, folder or argument holding a NUL is refused, rather than cut short") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path::string_type nul(1, fs::path::value_type());
    const auto refused = [](
        const fs::path& program,
        const std::vector<std::string>& args,
        const fs::path& folder
    ) {
        ChildProcess child;
        const bool started = child.start(program, args, folder);
        return !started && !child.running() && child.takeOutput().find("holds a NUL") != std::string::npos;
    };
    CHECK(refused(listener, {std::string("cut\0short", 9)}, {}));
    CHECK(refused(listener.native() + nul + fs::path("x").native(), {}, {}));
    CHECK(refused(listener, {}, scratch().native() + nul + fs::path("x").native()));
}

TEST("a child program's input is empty, never this process's") {
    // This process's input never ends, as a terminal's does not.
#if defined(_WIN32)
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE input  = nullptr;
    HANDLE writer = nullptr;
    REQUIRE(CreatePipe(&input, &writer, &inheritable, 0));
    REQUIRE(SetStdHandle(STD_INPUT_HANDLE, input));
#else
    int input[2];
    REQUIRE(::pipe(input) == 0);
    REQUIRE(::dup2(input[0], STDIN_FILENO) == STDIN_FILENO);
#endif
    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"input"}));
    runToExit(child);
    CHECK(withoutReturns(child.answer()) == "ended\n");
    CHECK(!child.running());
}

TEST("a child program's input, answer and errors are its own, though this process's are closed") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // The pipes are given the numbers these had.
        for (int fd = 0; fd < 3; ++fd) close(fd);
        ChildProcess child;
        const char* script = "echo out; echo err >&2; if read line; then echo read; else echo ended; fi";
        REQUIRE(child.start("/bin/sh", {"-c", script}));
        CHECK(runToExit(child) == "err\n");
        CHECK(child.answer() == "out\nended\n");
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a batch file gets each argument whole, or does not start") {
#if !defined(_WIN32)
    Vkm::Test::skip("a batch file is Windows'");
#else
    // cmd.exe runs a batch file and reads its line: & runs a command, = splits an argument, and a backslash escapes nothing.
    const fs::path batch = scratch() / "R&D" / "args.bat";
    Vkm::Test::writeText(batch, "@echo [%1] [%2] [%3] [%4]\r\n");
    ChildProcess child;
    REQUIRE(child.start(batch, {"Tom&echo.INJECTED", "two words", "x=y", "C:\\dir\\"}));
    runToExit(child);
    const std::string output   = child.answer();
    const std::string expected = "[\"Tom&echo.INJECTED\"] [\"two words\"] [\"x=y\"] [\"C:\\dir\\\"]";
    CHECK(output.find(expected) != std::string::npos);
    CHECK(child.exitCode() == 0);

    // What quotes do not keep from it: a quote, a variable, a line break.
    for (const char* refused : {"100%OS%", "say \"hi\"", "two\nlines"}) {
        CHECK(!child.start(batch, {refused}));
        CHECK(!child.running());
        CHECK(child.takeOutput().find(refused) != std::string::npos);
    }
    // Named with a dot or a space after it, which the system drops, or by its extension alone, it is still a batch file.
    const fs::path bare = scratch() / "R&D" / ".bat";
    Vkm::Test::writeText(bare, "@echo [%1]\r\n");
    for (const std::string& name : {batch.string() + ".", batch.string() + " ", batch.string() + ". ", bare.string()}) {
        CHECK(!child.start(name, {"100%OS%"}));
        CHECK(!child.running());
        CHECK(child.takeOutput().find("100%OS%") != std::string::npos);
    }
    const fs::path named = scratch() / "100%OS%" / "args.bat";
    Vkm::Test::writeText(named, "@echo ran\r\n");
    CHECK(!child.start(named, {}));
    CHECK(child.takeOutput().find(named.string()) != std::string::npos);
#endif
}

TEST("a batch file with no ComSpec runs the system's cmd.exe, never one a search by name finds first") {
#if !defined(_WIN32)
    Vkm::Test::skip("a batch file is Windows'");
#else
    // A cmd.exe in this process's working folder, which a search by name reaches before the system's folders.
    fs::copy_file(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, scratch() / "cmd.exe");
    Vkm::Test::writeText(scratch() / "say.bat", "@echo from the batch\r\n");
    const fs::path before = fs::current_path();
    fs::current_path(scratch());
    REQUIRE(SetEnvironmentVariableW(L"ComSpec", nullptr));
    ChildProcess child;
    REQUIRE(child.start(scratch() / "say.bat", {}));
    runToExit(child);
    fs::current_path(before);
    CHECK(child.answer().find("from the batch") != std::string::npos);
#endif
}

TEST("a batch file runs through the shell ComSpec names, however long its path") {
#if !defined(_WIN32)
    Vkm::Test::skip("a batch file is Windows'");
#else
    // The listener as the shell, which says it has started where cmd.exe would run the batch file: named short, and by a name as long as MAX_PATH, each "." in it no folder at all.
    Vkm::Test::writeText(scratch() / "say.bat", "@echo from the batch\r\n");
    fs::create_directories(scratch() / "shell");
    fs::copy_file(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, scratch() / "shell" / "shell.exe");
    for (const size_t length : {size_t{0}, size_t{MAX_PATH}}) {
        fs::path shell = scratch() / "shell";
        while (shell.wstring().size() < length) shell /= ".";
        shell /= "shell.exe";
        // Run from the suite's folder, where Windows finds the libraries it loads.
        ChildProcess child;
        if (!child.start(shell, {"where"}, Vkm::Platform::executableDir())) {
            Vkm::Test::skip("this system starts no program named past MAX_PATH");
        }
        runToExit(child);
        REQUIRE(SetEnvironmentVariableW(L"ComSpec", shell.c_str()));
        REQUIRE(child.start(scratch() / "say.bat", {}, Vkm::Platform::executableDir()));
        CHECK(outputUntil(child, "started").find("started") != std::string::npos);
        child.stop();
        CHECK(child.answer().find("from the batch") == std::string::npos);
    }
#endif
}

TEST("a dynamic library loads, gives its symbol, and unloads") {
    const fs::path built = builtLibrary();
    DynamicLibrary library;
    CHECK(!library.isLoaded());
    CHECK(library.symbol("vkmFixtureAnswer") == nullptr);
    REQUIRE(library.load(built));
    CHECK(library.isLoaded());
    CHECK(answerOf(library) == 42);
    CHECK(library.symbol("noSuchSymbol") == nullptr);
    library.unload();
    library.unload();
    CHECK(!library.isLoaded());
    CHECK(library.symbol("vkmFixtureAnswer") == nullptr);

    DynamicLibrary missing;
    CHECK(!missing.load(scratch() / "missing.so"));
    CHECK(Vkm::Test::logText().find("missing.so") != std::string::npos);
}

TEST("a library loaded through a copy leaves its original free to be rewritten while the copy runs") {
    const fs::path built = builtLibrary();
    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    CHECK(library.isLoaded());
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()).size() == 2u);

    // The build writes over the original, as a rebuild does.
    Vkm::Test::writeText(built, "not a library any more");
    CHECK(Vkm::Test::readText(built) == "not a library any more");
    CHECK(answerOf(library) == 42);
#if defined(_WIN32)
    CHECK(fs::remove(built));
#endif
}

TEST("a library named with no folder loads through a copy beside it, in the working folder") {
    const fs::path built   = builtLibrary();
    const fs::path working = fs::current_path();
    fs::current_path(built.parent_path());
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built.filename());
    fs::current_path(working);
    REQUIRE(loaded);
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()).size() == 2u);
#if !defined(_WIN32)
    // Loaded by its absolute path, not found by a search that an empty entry of the library path would point at this folder.
    Dl_info loadedFrom{};
    REQUIRE(::dladdr(library.symbol("vkmFixtureAnswer"), &loadedFrom) != 0);
    CHECK(fs::path(loadedFrom.dli_fname).is_absolute());
#endif
}

TEST("two copies of one library take two names, and unload removes its own copy and leaves the original") {
    const fs::path built   = builtLibrary();
    const std::string stem = built.stem().string();
    DynamicLibrary first;
    DynamicLibrary second;
    REQUIRE(first.loadCopy(built));
    REQUIRE(second.loadCopy(built));
    CHECK(answerOf(first) == 42);
    CHECK(answerOf(second) == 42);

    std::vector<std::string> names = namesIn(built.parent_path());
    CHECK(names.size() == 3u);
    for (const std::string& name : names) {
        CHECK((name == built.filename().string() || name.rfind(stem + ".loaded.", 0) == 0));
    }

    first.unload();
    CHECK(namesIn(built.parent_path()).size() == 2u);
    CHECK(answerOf(second) == 42);
    second.unload();
    CHECK(namesIn(built.parent_path()) == std::vector<std::string>{built.filename().string()});
}

TEST("a copy's name another file already has is stepped past, and that file is left as it was") {
    const fs::path built = builtLibrary();
    const std::string firstCopy = built.stem().string() + ".loaded." + std::to_string(processId()) + ".0";
    // As a process that ended, and had this one's id, may have left it.
    const fs::path taken = built.parent_path() / (firstCopy + built.extension().string());
    Vkm::Test::writeText(taken, "another process's copy");

    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    CHECK(answerOf(library) == 42);
    CHECK(Vkm::Test::readText(taken) == "another process's copy");
    CHECK(namesIn(built.parent_path()).size() == 3u);
    library.unload();
    CHECK(fs::exists(taken));
}

TEST("every copy's name an ended process with this one's id left is stepped past, however many it left") {
    // The names loadCopy tries in turn, from its first: as many as a process loading copies over and over could leave by ending at once.
    constexpr size_t LEFT = 40;
    const fs::path built = builtLibrary();
    const std::string copy = built.stem().string() + ".loaded." + std::to_string(processId()) + ".";
    for (size_t n = 0; n < LEFT; ++n) {
        Vkm::Test::writeText(built.parent_path() / (copy + std::to_string(n) + built.extension().string()), "left");
    }

    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()).size() == LEFT + 2);
    library.unload();
    CHECK(namesIn(built.parent_path()).size() == LEFT + 1);
}

TEST("from a folder that takes no copy the library loads in place, and any other copy failure loads nothing") {
    // A missing library: the copy fails for a reason that is no folder's, and nothing is tried.
    DynamicLibrary refused;
    CHECK(!refused.loadCopy(scratch() / "bin" / "libnothing.so"));
    CHECK(!refused.isLoaded());
    CHECK(Vkm::Test::logText().find("libnothing.so") != std::string::npos);

#if defined(_WIN32)
    Vkm::Test::skip("a folder is made read-only here by its POSIX mode");
#else
    const fs::path built = builtLibrary();
    REQUIRE(::chmod(built.parent_path().c_str(), 0555) == 0);
    const bool writable = ::access(built.parent_path().c_str(), W_OK) == 0;
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    ::chmod(built.parent_path().c_str(), 0755);
    if (writable) Vkm::Test::skip("this user writes into a read-only folder");
    CHECK(loaded);
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()) == std::vector<std::string>{built.filename().string()});
    CHECK(Vkm::Test::logText().find("loads in place") != std::string::npos);
    library.unload();
    CHECK(fs::exists(built));
#endif
}

TEST("a library that cannot be read is refused, not loaded in place, though its folder takes files") {
    const fs::path built = builtLibrary();
#if defined(_WIN32)
    // Held as a linker holds what it writes: shared with nothing.
    const HANDLE writer = CreateFileW(
        built.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    REQUIRE(writer != INVALID_HANDLE_VALUE);
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    CloseHandle(writer);
#else
    REQUIRE(::chmod(built.c_str(), 0) == 0);
    const bool readable = ::access(built.c_str(), R_OK) == 0;
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    ::chmod(built.c_str(), 0755);
    if (readable) Vkm::Test::skip("this user reads a file whose mode lets nobody read it");
#endif
    CHECK(!loaded);
    CHECK(!library.isLoaded());
    CHECK(Vkm::Test::logText().find("is not loaded") != std::string::npos);
    CHECK(namesIn(built.parent_path()) == std::vector<std::string>{built.filename().string()});
}

TEST("loading a copy deletes the copies a process left behind, and nothing else beside them") {
    const fs::path built  = builtLibrary();
    const fs::path folder = built.parent_path();
    const std::string stem      = built.stem().string();
    const std::string extension = built.extension().string();
    for (const std::string& name : {stem + ".loaded.0" + extension, stem + ".loaded.17" + extension}) {
        fs::copy_file(built, folder / name);
    }
    Vkm::Test::writeText(folder / (stem + ".loaded.notes.txt"), "kept");
    Vkm::Test::writeText(folder / ("other.loaded.3" + extension), "kept");
    Vkm::Test::writeText(folder / (stem + extension + ".bak"), "kept");

    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    library.unload();
    const std::vector<std::string> expected = [&] {
        std::vector<std::string> names = {
            built.filename().string(),
            stem + ".loaded.notes.txt",
            "other.loaded.3" + extension,
            stem + extension + ".bak",
        };
        std::sort(names.begin(), names.end());
        return names;
    }();
    CHECK(namesIn(folder) == expected);
}

TEST("loading a copy leaves the copies of processes that run, this one's too, and deletes what an ended one left") {
    // Given "load", the listener loads a copy and never asks, so stop() ends it with the copy loaded.
    const fs::path built  = builtLibrary();
    const fs::path folder = built.parent_path();
    ChildProcess other;
    REQUIRE(other.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"load", built.string()}));
    REQUIRE(outputUntil(other, "started").find("started") != std::string::npos);
    DynamicLibrary mine;
    REQUIRE(mine.loadCopy(built));
    DynamicLibrary again;
    REQUIRE(again.loadCopy(built));
    CHECK(namesIn(folder).size() == 4u);
    // Not even tried: on Windows a loaded copy would stay anyway, and be said to.
    CHECK(Vkm::Test::logText().empty());
    CHECK(answerOf(mine) == 42);

    other.stop();
    mine.unload();
    again.unload();
    CHECK(namesIn(folder).size() == 2u);
    REQUIRE(mine.loadCopy(built));
    mine.unload();
    CHECK(namesIn(folder) == std::vector<std::string>{built.filename().string()});
}

TEST("a copy that cannot be deleted is said so, by unload and by the next load") {
    const fs::path built  = builtLibrary();
    const fs::path folder = built.parent_path();
    // For the next load, which leaves this process's copies: one whose name gives no process.
    const std::string left = built.stem().string() + ".loaded.17" + built.extension().string();
    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    fs::copy_file(built, folder / left);
    std::string copy;
    for (const std::string& name : namesIn(folder)) {
        if (name != built.filename().string() && name != left) copy = name;
    }
    REQUIRE(!copy.empty());
#if defined(_WIN32)
    // Loaded twice, so the first unload leaves it mapped, and Windows deletes no mapped file.
    DynamicLibrary again;
    REQUIRE(again.load(folder / copy));
    DynamicLibrary held;
    REQUIRE(held.load(folder / left));
#else
    REQUIRE(::chmod(folder.c_str(), 0555) == 0);
    const bool writable = ::access(folder.c_str(), W_OK) == 0;
#endif
    library.unload();
    const std::string unloaded = Vkm::Test::logText();
    DynamicLibrary next;
    static_cast<void>(next.loadCopy(built));
    const std::string swept = Vkm::Test::logText().substr(unloaded.size());
#if !defined(_WIN32)
    ::chmod(folder.c_str(), 0755);
    if (writable) Vkm::Test::skip("this user writes into a read-only folder");
#endif
    CHECK(fs::exists(folder / copy));
    CHECK(fs::exists(folder / left));
    CHECK(unloaded.find(copy) != std::string::npos);
    CHECK(swept.find(left) != std::string::npos);
}

TEST("a copy whose folder is not there, or is a file, is refused and said once") {
    DynamicLibrary library;
    const fs::path missing = scratch() / "missing" / "game";
    CHECK(!library.loadCopy(missing));
    const std::string first = Vkm::Test::logText();
    CHECK(first.find(missing.string()) != std::string::npos);
    CHECK(std::count(first.begin(), first.end(), '\n') == 1);

    // A file where the folder would be.
    const fs::path file = scratch() / "file";
    Vkm::Test::writeText(file, "");
    CHECK(!library.loadCopy(file / "game"));
    const std::string second = Vkm::Test::logText().substr(first.size());
    CHECK(second.find(file.string()) != std::string::npos);
    CHECK(std::count(second.begin(), second.end(), '\n') == 1);
}

TEST("a copy whose folder cannot be listed still loads, and says the copies there stay") {
#if defined(_WIN32)
    Vkm::Test::skip("a folder is made unlistable here by its POSIX mode");
#else
    const fs::path built  = builtLibrary();
    const fs::path folder = built.parent_path();
    REQUIRE(::chmod(folder.c_str(), 0300) == 0);
    std::error_code unlisted;
    const fs::directory_iterator listing(folder, unlisted);
    const bool listable = !unlisted;
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    library.unload();
    ::chmod(folder.c_str(), 0755);
    if (listable) Vkm::Test::skip("this user lists a folder whose mode lets nobody list it");
    CHECK(loaded);
    CHECK(Vkm::Test::logText().find("Cannot look for copies") != std::string::npos);
#endif
}

TEST("a program deeper in a tree than MAX_PATH finds the folder it is in") {
    // Past Windows' 260 characters, and short of the page a Linux path is named in.
    fs::path deep = scratch();
    while (deep.string().size() < 300) deep /= "a_folder_further_down";
    const DeepCopy listener(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, deep);

    // Run from the suite's folder, where Windows finds the libraries it loads. Windows starts a program past MAX_PATH only where long paths are turned on.
    ChildProcess child;
#if defined(_WIN32)
    if (!child.start(listener.path(), {"where"}, Vkm::Platform::executableDir())) {
        Vkm::Test::skip("this system starts no program past MAX_PATH");
    }
#else
    REQUIRE(child.start(listener.path(), {"where"}, Vkm::Platform::executableDir()));
#endif
    runToExit(child);
    std::string said = child.answer();
    said.erase(said.find_last_not_of("\r\n") + 1);
    std::error_code ec;
    CHECK(fs::equivalent(said, deep, ec));
}

TEST("the executable's folder is the suite's, and the user's folders are where the system keeps them") {
    // Wherever the build puts the suite: a consumer's build gathers executables in a folder of its own.
    REQUIRE(!Vkm::Platform::executableDir().empty());
    CHECK(fs::is_regular_file(Vkm::Platform::executableDir() / VKM_TEST_EXECUTABLE));
#if defined(_WIN32)
    _putenv_s("APPDATA", "C:\\config here");
    _putenv_s("LOCALAPPDATA", "C:\\state here");
    CHECK(Vkm::Platform::userConfigDir() == fs::path("C:\\config here"));
    CHECK(Vkm::Platform::userStateDir() == fs::path("C:\\state here"));
    // The system's own, which no variable moves.
    CHECK(Vkm::Platform::userDocumentsDir().is_absolute());
#else
    setenv("XDG_CONFIG_HOME", "/config here", 1);
    setenv("XDG_STATE_HOME", "/state here", 1);
    setenv("HOME", "/home/someone", 1);
    CHECK(Vkm::Platform::userConfigDir() == fs::path("/config here"));
    CHECK(Vkm::Platform::userStateDir() == fs::path("/state here"));
    CHECK(Vkm::Platform::userDocumentsDir() == fs::path("/home/someone"));

    // Unset, blank or relative, the home's own.
    unsetenv("XDG_CONFIG_HOME");
    setenv("XDG_STATE_HOME", "", 1);
    CHECK(Vkm::Platform::userConfigDir() == fs::path("/home/someone/.config"));
    CHECK(Vkm::Platform::userStateDir() == fs::path("/home/someone/.local/state"));
    setenv("XDG_CONFIG_HOME", "config here", 1);
    setenv("XDG_STATE_HOME", "state here", 1);
    CHECK(Vkm::Platform::userConfigDir() == fs::path("/home/someone/.config"));
    CHECK(Vkm::Platform::userStateDir() == fs::path("/home/someone/.local/state"));

    unsetenv("XDG_CONFIG_HOME");
    unsetenv("XDG_STATE_HOME");
    unsetenv("HOME");
    CHECK(Vkm::Platform::userConfigDir().empty());
    CHECK(Vkm::Platform::userStateDir().empty());
    CHECK(Vkm::Platform::userDocumentsDir().empty());
#endif
}

TEST("a file's claim is refused to a second, from this process too, and taken once the first is gone") {
    const fs::path path = scratch() / "claim";
    {
        FileLock first(path);
        REQUIRE(first.held());
        CHECK(fs::exists(path));
        const FileLock second(path);
        CHECK(!second.held());
        const FileLock moved(std::move(first));
        CHECK(moved.held());
        CHECK(!FileLock(path).held());
    }
    const FileLock again(path);
    CHECK(again.held());
    // Refused for its holder, which is no failure.
    CHECK(Vkm::Test::logText().empty());
}

TEST("a claimed file is read and written through another handle, this process's own too") {
    // As a log is: claimed, then written by a logger that opens it itself, its first line at byte 0.
    const fs::path path = scratch() / "claim";
    const FileLock held(path);
    REQUIRE(held.held());
    Vkm::Test::writeText(path, "a line\n");
    CHECK(Vkm::Test::readText(path) == "a line\n");
}

TEST("a claim moved over another lets the other go") {
    const fs::path first  = scratch() / "first";
    const fs::path second = scratch() / "second";
    FileLock held(first);
    FileLock other(second);
    REQUIRE(held.held());
    REQUIRE(other.held());
    held = std::move(other);
    CHECK(held.held());
    CHECK(FileLock(first).held());
    CHECK(!FileLock(second).held());
}

TEST("a claim on a file that cannot be opened is refused and says why") {
    // Its folder is not there.
    const fs::path path = scratch() / "missing" / "claim";
    CHECK(!FileLock(path).held());
    CHECK(Vkm::Test::logText().find("Cannot open '" + path.string() + "' to claim it") != std::string::npos);
}

TEST("a claim refused for any reason but its holder says why") {
#if defined(_WIN32)
    // The null device opens as a file does, and takes no lock.
    const FileLock device(fs::path("NUL"));
    if (device.held()) Vkm::Test::skip("this system's null device takes a lock");
    CHECK(Vkm::Test::logText().find("'NUL'") != std::string::npos);
#else
    Vkm::Test::skip("every file Linux opens here takes a flock, or is refused it for its holder");
#endif
}

TEST("a file a claim makes takes the mode any file the process writes takes") {
#if defined(_WIN32)
    Vkm::Test::skip("a mode is POSIX's");
#else
    // No mask, so a mode chosen by the claim shows as itself rather than through the user's umask.
    const mode_t mask = ::umask(0);
    const fs::path claimed = scratch() / "claim";
    const fs::path written = scratch() / "written";
    const FileLock held(claimed);
    Vkm::Test::writeText(written, "");
    ::umask(mask);
    REQUIRE(held.held());
    CHECK(fs::status(claimed).permissions() == fs::status(written).permissions());
#endif
}

TEST("a file's claim ends with its process, even one that aborts") {
    const fs::path path = scratch() / "claim";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        const FileLock held(path);
        if (held.held()) std::abort();
    });
    CHECK(ended == Vkm::Test::Ended::Stopped);
    CHECK(FileLock(path).held());
}

TEST("a process that listens for a stop is not killed by SIGINT or SIGTERM, and is told") {
#if defined(_WIN32)
    Vkm::Test::skip("the signals are raised here as POSIX raises them");
#else
    for (const int stop : {SIGINT, SIGTERM}) {
        const fs::path told = scratch() / ("told" + std::to_string(stop));
        const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
            Vkm::Platform::listenForStop();
            std::raise(stop);
            if (Vkm::Platform::stopRequested()) Vkm::Test::writeText(told, "yes");
        });
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::readText(told) == "yes");
    }
#endif
}

TEST("a process that never listens keeps the system's default, though it asks, and SIGINT ends it") {
#if defined(_WIN32)
    Vkm::Test::skip("the signals are raised here as POSIX raises them");
#else
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        if (Vkm::Platform::stopRequested()) _exit(1);
        std::raise(SIGINT);
        _exit(0);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGINT);
#endif
}

TEST("a process that cannot hear a parent's stop says so") {
#if defined(_WIN32)
    // Its event's name taken by an object of another kind, so the event cannot be opened.
    const std::wstring name = Vkm::Platform::stopEventName(GetCurrentProcessId());
    const HANDLE taken = CreateMutexW(nullptr, FALSE, name.c_str());
    REQUIRE(taken != nullptr);
    Vkm::Platform::listenForStop();
    CHECK(!Vkm::Platform::stopRequested());
    CloseHandle(taken);
    CHECK(Vkm::Test::logText().find("ChildProcess::stop") != std::string::npos);
#else
    Vkm::Test::skip("a parent's stop is SIGTERM here, which nothing keeps from a process");
#endif
}

TEST("a crash leaves a report in the folder given: what it said of itself, what crashed, and the stack from the crashing function") {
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
    // The fixture reaches for a null pointer.
    const auto says = [&](const std::string& text) { return report.find(text) != std::string::npos; };
    const std::string atNull = ", at memory 0x0000000000000000\n";
#if defined(_WIN32)
    CHECK(says("Crashed: an access violation (memory it may not reach)" + atNull));
    bool dumped = false;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder)) {
        dumped = dumped || entry.path().extension() == ".dmp";
    }
    CHECK(dumped);
#else
    CHECK(says("Crashed: SIGSEGV (memory it may not reach)" + atNull));
#endif

    // The top frame is the crashing function, in the library it is in, at an address its symbols read.
    DynamicLibrary loaded;
    REQUIRE(loaded.load(library));
    const uintptr_t crashing = inModule(loaded, symbol);
    const uintptr_t ends     = functionEnd(loaded, symbol);
    const auto top = frameAddress(report, 0);
    REQUIRE(top.has_value());
    REQUIRE(ends != UINTPTR_MAX);
    CHECK(*top >= crashing);
    CHECK(*top < ends);
    // A stack far short of the frames a report reads, in a text far short of its room.
    CHECK(!says(DEEPER));
    CHECK(!says(CUT));
    CHECK(frameLine(report, 0).find(library.filename().string()) != std::string::npos);
    // Once: the handler's own frames, above it, are left out, and the crashing function is not listed again below them.
    const std::string name = library.filename().string();
    CHECK(report.find(name, report.find(name) + 1) == std::string::npos);
    // Its callers below it: the listener, and what started it. Where they are missing the report is shown, as the walk of the stack is what it holds.
    if (frameLine(report, 2).empty()) Vkm::Test::fail(__FILE__, __LINE__, "no frame #2 below the crashing function, in the report:\n" + report);
}

TEST("a crash in a library deeper in a tree than MAX_PATH names the library whole") {
    // Past Windows' 260 characters, where a name read into MAX_PATH loses its end: the file's name.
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
    // 6: the listener could not load it, as Windows loads no library past MAX_PATH where long paths are off.
    if (child.exitCode() == 6) Vkm::Test::skip("this system loads no library past MAX_PATH");
#endif
    CHECK(frameLine(reportIn(folder), 0).find(library.filename().string()) != std::string::npos);
}

TEST("a call to where no code is, through a null, a stray or a data pointer, leaves a report of the call, which says no frame below it is read") {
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
        // The call that went there, in the function that made it, and nothing below it.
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

TEST("a stack overflow, on the thread that asked for reports or on a pool worker's, leaves a report") {
#if defined(_WIN32)
    // Wine leaves an overflow's handler one page, whatever the thread's guarantee asks for.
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
#else
        CHECK(report.find("Crashed: SIGSEGV") != std::string::npos);
#endif
        // Its frames name the library the overflow is in: on Windows by its file alone.
        CHECK(report.find(library.filename().string()) != std::string::npos);
        // Far deeper than a report reads, which it says after the frames it read.
        CHECK(report.find(DEEPER) != std::string::npos);
    }
}

TEST("a report whose text outgrows its room says where it is cut, after what crashed and the stack's top") {
#if defined(_WIN32)
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) Vkm::Test::skip("Wine keeps no stack for an overflow's report");
#endif
    // An overflow in a library whose path is thousands of characters long: each of the frames read names it, far past a report's 32 KiB.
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
    // 6: the listener could not load it, as Windows loads no library past MAX_PATH where long paths are off.
    if (child.exitCode() == 6) Vkm::Test::skip("this system loads no library past MAX_PATH");
#endif
    const std::string report = reportIn(folder);
    CHECK(report.find("Crashed: ") != std::string::npos);
    CHECK(report.find(library.filename().string()) != std::string::npos);
    REQUIRE(report.size() > DEEPER.size() + CUT.size());
    CHECK(report.compare(report.size() - DEEPER.size() - CUT.size(), std::string::npos, DEEPER + CUT) == 0);
}

TEST("a crash ends the process as it would have ended it, and an abort leaves a report too") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    const auto crashes = [&](const fs::path& folder, const char* how) {
        std::fflush(nullptr);
        const pid_t child = fork();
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

TEST("a crash stack ending gives its thread back the alternate stack it had, which a sanitizer's runtime unmaps as the thread ends") {
#if defined(_WIN32)
    Vkm::Test::skip("a crash stack on Windows is the thread's guarantee, kept for its life");
#else
    // On a thread of its own, whose stack this test may change; checked, not required, as a throw would end the suite.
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
        // None again before the thread ends, or a sanitizer's runtime would unmap this one.
        own.ss_flags = SS_DISABLE;
        sigaltstack(&own, nullptr);
    }).join();
#endif
}

TEST("a crash on a second thread while the first's report is written waits: the report is whole, and the first's signal ends the process") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        // A tick each 10 ms, as a sampling profiler's, on the second crash's thread alone, cuts short each wait it lands in; past 20 s one ends the child rather than the suite's wait.
        struct sigaction tick{};

        tick.sa_handler = [](int) {
            static volatile sig_atomic_t s_ticks = 0;
            s_ticks = s_ticks + 1;
            if (s_ticks > 2000) _exit(9);
        };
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
        // A log of the child's own, whose writer thread a fork does not bring, held on a console nobody reads: the first crash's report waits out flushAtCrash's bound. Its pipe is a page, the least one holds, which the lines below outgrow on any system.
        int console[2];
        if (pipe(console) != 0 || fcntl(console[1], F_SETPIPE_SZ, 1) < 0 || dup2(console[1], STDERR_FILENO) < 0) _exit(5);
        Vkm::Log::close();
        if (!Vkm::Log::open(scratch() / "two.log", "VKM-TESTS", Vkm::Log::Level::Info)) _exit(4);
        const std::string padding(100, '.');
        for (size_t line = 0; line < Vkm::Log::QUEUE_BYTES / 2 / 100; ++line) LOG_INFO("%s", padding.c_str());
        std::thread([ticks] {
            pthread_sigmask(SIG_UNBLOCK, &ticks, nullptr);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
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

TEST("a crash on a second thread while the first's report is stuck, as on the loader's lock that crash holds, ends the process ten seconds on") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    std::fflush(nullptr);
    const auto began  = std::chrono::steady_clock::now();
    const pid_t child = fork();
    if (child == 0) {
        // A tick each 10 ms, as a sampling profiler's, on the second crash's thread alone, cuts short each wait it lands in, and the second crash still waits ten seconds in all; past 30 s one ends the child rather than the suite's wait.
        struct sigaction tick{};

        tick.sa_handler = [](int) {
            static volatile sig_atomic_t s_ticks = 0;
            s_ticks = s_ticks + 1;
            if (s_ticks > 3000) _exit(9);
        };
        tick.sa_flags = SA_RESTART;
        sigemptyset(&tick.sa_mask);
        sigaction(SIGALRM, &tick, nullptr);
        Vkm::Platform::reportCrashes(scratch() / "stuck", "a child of the suite");
        DynamicLibrary loaded;
        if (!loaded.load(library)) _exit(6);
        reinterpret_cast<void (*)()>(loaded.symbol("vkmFixtureCrashAtUnload"))();
        // The first crash, while the unload below holds the loader's lock its report asks for; its thread starts with the ticks blocked.
        sigset_t ticks;
        sigemptyset(&ticks);
        sigaddset(&ticks, SIGALRM);
        pthread_sigmask(SIG_BLOCK, &ticks, nullptr);
        std::thread([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::abort();
        }).detach();
        pthread_sigmask(SIG_UNBLOCK, &ticks, nullptr);
        const itimerval every{{0, 10000}, {0, 10000}};
        setitimer(ITIMER_REAL, &every, nullptr);
        loaded.unload();
        _exit(7);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGSEGV);
    // The second crash, a second into the unload, waited its ten seconds, and no more.
    const auto took = std::chrono::steady_clock::now() - began;
    CHECK(took >= std::chrono::seconds(11));
    CHECK(took < std::chrono::seconds(15));
    // Stuck as it reads the stack, the first's report still says what crashed.
    CHECK(reportIn(scratch() / "stuck").find("Crashed: SIGABRT") != std::string::npos);
#endif
}

TEST("a crash and an abort are handed, once, to what handled them before, which ends the process") {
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

TEST("an abort leaves a report whose stack starts where the abort was raised, the handler's own frames left out") {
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
    // Raised in the C runtime, which called abort's signal: the listener, whose handler wrote the report, comes below.
    for (size_t index = 0; index < 2; ++index) {
        const std::string line = frameLine(report, index);
        CHECK(!line.empty());
        CHECK(line.find(VKM_TEST_LISTENER) == std::string::npos);
        CHECK(line.find(" in no module") == std::string::npos);
    }
}

TEST("a fault is handed to the handler installed before as the system gave it, the memory it reached included") {
#if defined(_WIN32)
    Vkm::Test::skip("the crashes are signals here, raised in a fork");
#else
    const fs::path library = builtLibrary();
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        // A hang ends the child rather than the suite's wait.
        alarm(10);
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

TEST("a crash's report starts at the very instruction that crashed, where the system's context says it stopped") {
#if !defined(__linux__) || !defined(__x86_64__)
    Vkm::Test::skip("the context's instruction pointer is read here as x86-64's on Linux");
#else
    // Loaded before the fork, so the child has it at the suite's addresses.
    DynamicLibrary loaded;
    REQUIRE(loaded.load(builtLibrary()));
    int stopped[2];
    REQUIRE(pipe(stopped) == 0);
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        // A hang ends the child rather than the suite's wait.
        alarm(10);
        if (dup2(stopped[1], STDOUT_FILENO) < 0) _exit(5);
        struct sigaction before{};

        // Answers where the fault stopped, as the context the system gave has it.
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
    // The report gives the address in the library's own file: the symbol's there, and how far past it the fault stopped.
    const uintptr_t symbol = reinterpret_cast<uintptr_t>(loaded.symbol("vkmFixtureCrash"));
    const auto top = frameAddress(reportIn(scratch() / "exact"), 0);
    REQUIRE(top.has_value());
    CHECK(*top == inModule(loaded, "vkmFixtureCrash") + (static_cast<uintptr_t>(at) - symbol));
#endif
}

TEST("a crash's signal a process sent, as kill does, is reported with no memory: only a fault reaches for some") {
#if defined(_WIN32)
    Vkm::Test::skip("a signal a process sends is POSIX's");
#else
    std::fflush(nullptr);
    const pid_t child = fork();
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

TEST("a crash's signal a process sent is handed to the handler installed before, though no fault comes again") {
#if defined(_WIN32)
    Vkm::Test::skip("a signal a process sends is POSIX's");
#else
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        // A hang ends the child rather than the suite's wait.
        alarm(10);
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

TEST("a fault the system gives no address, as x86-64 gives a wild pointer's, is reported with no memory") {
#if !defined(__linux__) || !defined(__x86_64__)
    Vkm::Test::skip("a general-protection fault's SI_KERNEL is Linux's on x86-64");
#else
    const fs::path library = builtLibrary();
    std::fflush(nullptr);
    const pid_t child = fork();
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

TEST("a crash's report goes in the folder reportCrashes was given, though the working folder changed since") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    fs::create_directories(scratch() / "moved");
    std::fflush(nullptr);
    const pid_t child = fork();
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

TEST("a report folder whose path leaves the longest report's name room takes reports, and one a character longer is said and takes none") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    // In the longest path Linux opens: the folder, a separator, crash-<date>-<time>-<a 64-bit id>.txt and the path's end.
    const size_t name    = std::string("crash-20261209-120000-").size() + 20 + std::string(".txt").size();
    const size_t longest = PATH_MAX - 1 - name - 1;
    for (const size_t length : {longest, longest + 1}) {
        fs::path folder = scratch() / std::to_string(length);
        while (folder.string().size() + 102 < length) folder /= std::string(100, 'f');
        folder /= std::string(length - folder.string().size() - 1, 'g');
        REQUIRE(folder.string().size() == length);
        std::fflush(nullptr);
        const pid_t child = fork();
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

TEST("a report keeps the first 16 KiB of what it is told of the program, the log saying when it cuts, and still says what crashed") {
#if defined(_WIN32)
    Vkm::Test::skip("the crash is a signal here, raised in a fork");
#else
    const std::string kept(16 * 1024, 'a');
    for (const std::string& about : {kept, kept + std::string(100, 'b')}) {
        const fs::path folder = scratch() / std::to_string(about.size());
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            Vkm::Platform::reportCrashes(folder, about);
            kill(getpid(), SIGSEGV);
            _exit(7);
        }
        int status = 0;
        REQUIRE(waitpid(child, &status, 0) == child);
        REQUIRE(WIFSIGNALED(status));
        CHECK(reportIn(folder).rfind(kept + "\nCrashed: SIGSEGV", 0) == 0);
    }
    CHECK(Vkm::Test::countInLog("A crash report keeps the first 16384 bytes of the 16484") == 1);
    CHECK(Vkm::Test::countInLog("A crash report keeps") == 1);
#endif
}

TEST("crash reports asked for a second time stop the program, or without asserts are refused and said") {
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
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        // A log of the child's own, whose writer thread a fork does not bring, held on a console read a fifth of a second late: the line reaches the file before the process ends only if the crash waits for it. Its pipe is a page, the least one holds, which the lines below outgrow on any system.
        int console[2];
        if (pipe(console) != 0 || fcntl(console[1], F_SETPIPE_SZ, 1) < 0 || dup2(console[1], STDERR_FILENO) < 0) _exit(5);
        std::thread([drained = console[0]] {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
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

TEST("a failure is told to the person running the program, on Linux on its standard error") {
#if defined(_WIN32)
    Vkm::Test::skip("on Windows it is a message box, which waits for a person");
#else
    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"fail"}));
    const std::string output = runToExit(child);
    CHECK(child.exitCode() == 3);
    CHECK(output.find("The listener stops: the suite asked it to fail\n") != std::string::npos);
#endif
}

TEST("an executable that asks for the discrete GPU exports both drivers' requests, and elsewhere builds as it is") {
#if defined(_WIN32)
    const HMODULE self   = GetModuleHandleW(nullptr);
    const FARPROC nvidia = GetProcAddress(self, "NvOptimusEnablement");
    const FARPROC amd    = GetProcAddress(self, "AmdPowerXpressRequestHighPerformance");
    REQUIRE(nvidia != nullptr);
    REQUIRE(amd != nullptr);
    CHECK(*reinterpret_cast<const unsigned long*>(nvidia) == 1ul);
    CHECK(*reinterpret_cast<const int*>(amd) == 1);
#else
    Vkm::Test::skip("the exports are read on Windows alone; here the macro is nothing, and this file built");
#endif
}
