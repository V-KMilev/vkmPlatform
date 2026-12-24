// Tests child programs, and this process's folders and its stop.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <atomic>
    #include <cstddef>
    #include <fstream>
    #include <iterator>
    #include <linux/filter.h>
    #include <linux/seccomp.h>
    #include <poll.h>
    #include <pthread.h>
    #include <signal.h>
    #include <sys/prctl.h>
    #include <sys/resource.h>
    #include <sys/syscall.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

#include "vkm_platform/detail/stop_event.h"
#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/discrete_gpu.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "process_helpers.h"

// At file scope, as every executable that draws writes it. A test looks for what it exports on Windows.
VKM_PLATFORM_PREFER_DISCRETE_GPU()

using namespace Vkm::PlatformTest;

namespace {

using Vkm::Platform::ChildProcess;
using Vkm::Test::scratch;

constexpr std::chrono::milliseconds LONG_GRACE = std::chrono::minutes(1);  ///< For a program that ends when it is asked. A stop that takes less was heard, because what does not hear it runs for longer.

#if !defined(_WIN32)
std::ptrdiff_t descriptorCount() {
    return std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator());
}

// From now on the kernel refuses the system call in this process and in what it forks, as a kernel without the call does.
void refuseCall(long call) {
    sock_filter refuse[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(call), 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    const sock_fprog filter{static_cast<unsigned short>(std::size(refuse)), refuse};
    REQUIRE(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
    REQUIRE(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0);
    REQUIRE(syscall(call, -1, 0, 0) == -1);
    REQUIRE(errno == ENOSYS);
}
#endif

// Describes what a read of the listener's flood holds besides the flood's 'x's: the size read, and where every other run of text starts and what it says.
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

// Whether a started program holds none of this process's handles. This process leaves a pipe inheritable and closes its own end, so the pipe has no writer left unless the program holds one.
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

TEST("stop() ends a running program together with what it started") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    ChildProcess child(LONG_GRACE);
    const fs::path started   = scratch() / "started";
    const std::string script = "sleep 600 & echo $! > \"$0\"; sleep 600; echo never";
    REQUIRE(child.start("/bin/sh", {"-c", script, started.string()}));
    CHECK(child.running());
    WAIT_FOR(!Vkm::Test::readText(started).empty());
    const pid_t below = static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str()));
    REQUIRE(below > 0);
    const auto before = Clock::now();
    child.stop();
    CHECK(Clock::now() - before < LONG_GRACE);
    CHECK(!child.running());
    CHECK(child.exitCode() == -1);
    CHECK(child.answer().find("never") == std::string::npos);
    WAIT_FOR(::kill(below, 0) != 0);
#endif
}

TEST("a child program's errors arrive while it runs, and its output and its exit code once it has exited") {
    // The listener's "both" mode answers and speaks in turns. Once the file is there, it does so one last time and ends.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path go       = scratch() / "go";
    ChildProcess child;
    CHECK(child.exitCode() == -1);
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

TEST("start() fails and gives the system's reason when the program does not exist") {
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

TEST("stop() ends a program that ignores the request, and what it started, but not before the grace") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    const std::string deaf = "trap \"\" TERM; echo $$ > \"$0\"; exec sleep 600";
    // First the program itself ignores it, and then only what the program started.
    for (const std::string& script : {deaf, "/bin/sh -c '" + deaf + "' \"$0\" & wait"}) {
        constexpr auto GRACE = std::chrono::milliseconds(100);
        ChildProcess child(GRACE);
        const fs::path started = scratch() / std::to_string(script.size());
        REQUIRE(child.start("/bin/sh", {"-c", script, started.string()}));
        WAIT_FOR(!Vkm::Test::readText(started).empty());
        const pid_t ignores = static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str()));
        REQUIRE(ignores > 0);
        const auto before = Clock::now();
        child.stop();
        CHECK(Clock::now() - before >= GRACE);
        CHECK(!child.running());
        CHECK(child.exitCode() == -1);
        WAIT_FOR(::kill(ignores, 0) != 0);
    }
#endif
}

TEST("stop() ends what a program started, even when the program itself has exited") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    ChildProcess child(LONG_GRACE);
    const fs::path started   = scratch() / "started";
    const std::string script = "sleep 600 & echo $! > \"$0\"";
    REQUIRE(child.start("/bin/sh", {"-c", script, started.string()}));
    runToExit(child);
    REQUIRE(!child.running());
    const pid_t below = static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str()));
    REQUIRE(below > 0);
    const auto before = Clock::now();
    child.stop();
    CHECK(Clock::now() - before < LONG_GRACE);
    CHECK(child.exitCode() == 0);
    WAIT_FOR(::kill(below, 0) != 0);
#endif
}

TEST("start() fails and says why when no pipe can be made for the program") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // No descriptor is left to open, so making the first pipe fails.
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

TEST("start() fails and says why when the system allows no new process") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    if (geteuid() == 0) Vkm::Test::skip("the limit on a user's processes holds no root");
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        const std::ptrdiff_t before = descriptorCount();
        // This user may start no more processes, so fork() is refused.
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

TEST("start() fails and says why when the program's pipes take the last free descriptors") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // There is room for the six ends of the pipes and nothing more, so the child cannot open its empty input.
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

TEST("start() fails and says why when no thread can be made to read the program") {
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
        // The stacks of the threads that the fork left behind are kept for new threads. These threads take them all, so the next thread needs a new stack.
        std::atomic<bool>        done{false};
        std::vector<std::thread> holding;
        for (const rlim_t before = pages(); pages() == before;) {
            holding.emplace_back([&] {
                // WAIT_FOR's line could allocate, which the loop would take for a stack.
                while (!done.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            });
        }
        // There is room for the program, which fork() does not count, but not for one more stack: the room left is half a thread's default stack.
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
        CHECK(!child.start("/bin/sleep", {"600"}));
        CHECK(!child.running());
        // The program is ended and reaped, so this process has no child left, and its pipes are closed.
        CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
        CHECK(errno == ECHILD);
        CHECK(descriptorCount() == before);
        CHECK(child.takeOutput().find("no thread to read it") != std::string::npos);
        done = true;
        for (std::thread& thread : holding) thread.join();
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a relative path to a program starts from this process's working folder, not the child's") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path relative = fs::relative(listener, fs::current_path());
    // The listener starts a copy of itself by its argv[0], from scratch(). The copy writes the file.
    const fs::path finished = scratch() / "finished.txt";
    ChildProcess child;
    REQUIRE(child.start(relative, {"leave", finished.string()}, scratch()));
    CHECK(outputUntil(child, "started").find("started") != std::string::npos);
    WAIT_FOR(!Vkm::Test::readText(finished).empty());
    CHECK(Vkm::Test::readText(finished) == "finished");
    child.stop();

#if defined(_WIN32)
    // cmd.exe would look for a batch file from the folder it runs in.
    const fs::path batch = scratch() / "sub" / "hello.bat";
    Vkm::Test::writeText(batch, "@echo hello\r\n");
    fs::create_directories(scratch() / "elsewhere");
    REQUIRE(child.start(fs::relative(batch, fs::current_path()), {}, scratch() / "elsewhere"));
    runToExit(child);
    CHECK(child.answer().find("hello") != std::string::npos);
#endif
}

TEST("a program given by its name alone is looked for only in the working folder") {
    ChildProcess child;
    const fs::path before = fs::current_path();
    fs::current_path(scratch());
    // The listener is beside the suite, where a search by name on Windows would find it. No search is made.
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

TEST("a program counts as exited even while something it started still writes to its output") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    ChildProcess child;
#if defined(_WIN32)
    // start /b hands the batch file's output to the program it starts, a listener that does not listen for a stop.
    const fs::path batch = scratch() / "leave.bat";
    Vkm::Test::writeText(batch, "@start /b \"\" \"" + listener.string() + "\" deaf\r\n@exit /b 3\r\n");
    REQUIRE(child.start(batch, {}));
#else
    const fs::path started = scratch() / "started";
    REQUIRE(child.start("/bin/sh", {"-c", "sleep 600 & echo $! > \"$0\"; echo last; exit 3", started.string()}));
#endif
    runToExit(child);
    CHECK(!child.running());
    CHECK(child.exitCode() == 3);
#if !defined(_WIN32)
    CHECK(child.answer() == "last\n");
    CHECK(::kill(static_cast<pid_t>(std::atoi(Vkm::Test::readText(started).c_str())), 0) == 0);
#endif

    // The copy that "spill" leaves behind keeps writing to both pipes. Only what each pipe held when the program exited is read. It runs three times, because a reader that drains a pipe until it is empty may stop early by chance.
    for (int run = 0; run < 3; ++run) {
        REQUIRE(child.start(listener, {"spill"}));
        const std::string said = runToExit(child);
        CHECK(!child.running());
        CHECK(child.exitCode() == 4);
        // The failure shows whether the read ended before that line or went past where it should be.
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

TEST("a program that writes a lot and exits at once is read to its last line") {
    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"much"}));
    const std::string said = withoutReturns(runToExit(child));
    const std::string whole = std::string(1 << 20, 'x') + "last\n";
    CHECK(child.exitCode() == 0);
    CHECK(said == whole);
    CHECK(withoutReturns(child.answer()) == whole);
}

TEST("a program that closes its outputs and lives on counts as running until it exits") {
    const fs::path told = scratch() / "told";
    ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"mute", told.string()}));
    WAIT_FOR(Vkm::Test::readText(told) == "mute");
    CHECK(child.running());
    Vkm::Test::writeText(told, "go");
    runToExit(child);
    CHECK(!child.running());
    CHECK(child.exitCode() == 4);
}

TEST("the thread that reads a program sleeps while the program is quiet") {
#if !defined(__linux__)
    Vkm::Test::skip("a thread's time on the processor is read here from Linux's /proc");
#else
    const auto tasks = [] {
        std::set<std::string> ids;
        for (const fs::directory_entry& task : fs::directory_iterator("/proc/self/task")) ids.insert(task.path().filename().string());
        return ids;
    };
    // First a program whose pipes are open, and then one that has closed its own.
    for (const char* mode : {"heed", "mute"}) {
        const fs::path told = scratch() / mode;
        const std::set<std::string> before = tasks();
        ChildProcess child;
        REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {mode, told.string()}));
        std::string reader;
        for (const std::string& task : tasks()) reader = before.count(task) == 0 ? task : reader;
        REQUIRE(!reader.empty());
        WAIT_FOR(!Vkm::Test::readText(told).empty());

        // The thread's nanoseconds on the processor, those it waited for one, and how often it got one.
        const auto ran = [&] { return Vkm::Test::readText("/proc/self/task/" + reader + "/schedstat"); };
        if (ran().empty()) Vkm::Test::skip("this kernel keeps no schedstat");
        WAIT_FOR(sleeps(reader));
        const std::string then = ran();
        std::this_thread::sleep_for(std::chrono::seconds(1));
        CHECK(ran() == then);
        CHECK(child.running());
    }
#endif
}

TEST("a program can exit in the same moment as it is stopped") {
    // The program exits by itself. Each run stops it a little later, from before it has begun until after it has exited.
    constexpr int RUNS = 40;
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    ChildProcess child(LONG_GRACE);
    const auto began = Clock::now();
    REQUIRE(child.start(listener, {"where"}));
    runToExit(child);
    const auto took = Clock::now() - began;
#if !defined(_WIN32)
    child.stop();
    const std::ptrdiff_t before = descriptorCount();
#endif
    for (int run = 0; run < RUNS; ++run) {
        REQUIRE(child.start(listener, {"where"}));
        std::this_thread::sleep_for(took * run * 2 / RUNS);
        child.stop();
        CHECK(!child.running());
        CHECK((child.exitCode() == 0 || child.exitCode() == -1));
    }
#if !defined(_WIN32)
    CHECK(descriptorCount() == before);
    CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
    CHECK(errno == ECHILD);
#endif
}

TEST("start() starts nothing and says why on a kernel without pidfd_open") {
#if !defined(__linux__)
    Vkm::Test::skip("pidfd_open is Linux's");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        refuseCall(SYS_pidfd_open);
        const fs::path ran = scratch() / "ran";
        const std::ptrdiff_t before = descriptorCount();
        ChildProcess child;
        CHECK(!child.start("/bin/sh", {"-c", "echo yes > \"$0\"", ran.string()}));
        CHECK(!child.running());
        CHECK(child.takeOutput().find("Linux 5.3") != std::string::npos);
        CHECK(descriptorCount() == before);
        CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
        CHECK(!fs::exists(ran));
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("stop() first asks a program that listens for a stop, and ends at once one that does not") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    ChildProcess child(LONG_GRACE);
    REQUIRE(child.start(listener, {}));
    std::string output = outputUntil(child, "started");
    REQUIRE(output.find("started") != std::string::npos);
    auto before = Clock::now();
    child.stop();
    CHECK(Clock::now() - before < LONG_GRACE);
    output += child.takeOutput();
    CHECK(output.find("asked to stop") != std::string::npos);
    CHECK(!child.running());
    // Its own exit code is not reported.
    CHECK(child.exitCode() == -1);

    REQUIRE(child.start(listener, {"deaf"}));
    REQUIRE(outputUntil(child, "started").find("started") != std::string::npos);
    before = Clock::now();
    child.stop();
    CHECK(Clock::now() - before < LONG_GRACE);
    CHECK(!child.running());
    CHECK(child.takeOutput().find("asked to stop") == std::string::npos);
}

TEST("what a program started is given time to end, even when the program itself ends at once") {
    // The listener first starts a copy of itself that ignores a stop and writes "finished" after a second.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path finished = scratch() / "finished";
    ChildProcess child(LONG_GRACE);
    REQUIRE(child.start(listener, {"leave", finished.string()}));
    REQUIRE(outputUntil(child, "started").find("started") != std::string::npos);
    child.stop();
    CHECK(child.takeOutput().find("asked to stop") != std::string::npos);
    CHECK(Vkm::Test::readText(finished) == "finished");
}

TEST("stop() also asks what a program left running when it exited") {
    // The listener starts a copy of itself that listens for a stop, and exits once the copy listens.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path heard    = scratch() / "heard";
    ChildProcess child(LONG_GRACE);
    REQUIRE(child.start(listener, {"hand", heard.string()}));
    runToExit(child);
    REQUIRE(!child.running());
    REQUIRE(Vkm::Test::readText(heard) == "listening");
    child.stop();
    CHECK(Vkm::Test::readText(heard) == "asked");
    CHECK(child.exitCode() == 0);
}

TEST("a child program is asked to stop when the process that started it dies") {
#if defined(_WIN32)
    Vkm::Test::skip("a program is held here by its job, which the system ends with this process");
#else
    // The listener writes into the file that it listens for a stop, and later that it was asked.
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path heard    = scratch() / "heard";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        ChildProcess child;
        if (!child.start(listener, {"heed", heard.string()})) return;
        WAIT_FOR(Vkm::Test::readText(heard) == "listening");
        std::abort();
    });
    REQUIRE(ended == Vkm::Test::Ended::Stopped);
    WAIT_FOR(Vkm::Test::readText(heard) == "asked");
#endif
}

TEST("a program hears a request to stop even if SIGTERM was ignored or blocked where it started") {
#if defined(_WIN32)
    Vkm::Test::skip("asking is SIGTERM on Linux");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // Both pass through exec. If they were not reset, the program would never hear the request and would be ended after the grace.
        std::signal(SIGTERM, SIG_IGN);
        sigset_t term;
        sigemptyset(&term);
        sigaddset(&term, SIGTERM);
        REQUIRE(sigprocmask(SIG_BLOCK, &term, nullptr) == 0);
        ChildProcess child(LONG_GRACE);
        REQUIRE(child.start("/bin/sleep", {"600"}));
        const auto before = Clock::now();
        child.stop();
        CHECK(Clock::now() - before < LONG_GRACE);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a program starts with no signal blocked and with SIGPIPE at its default") {
#if defined(_WIN32)
    Vkm::Test::skip("signals are POSIX's");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // Both pass through exec. The host here ignores SIGPIPE, as a server does, and blocks a signal on the thread that starts the program.
        std::signal(SIGPIPE, SIG_IGN);
        sigset_t blocked;
        sigemptyset(&blocked);
        sigaddset(&blocked, SIGUSR1);
        REQUIRE(sigprocmask(SIG_BLOCK, &blocked, nullptr) == 0);
        ChildProcess child;
        REQUIRE(child.start("/bin/cat", {"/proc/self/status"}));
        runToExit(child);
        // Each is a signal mask in hex. Signal n is bit n - 1.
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

TEST("a child program inherits no handle but its own three") {
    CHECK(inheritsNone());
}

TEST("a child program inherits no descriptor even where the kernel has no close_range") {
#if !defined(SYS_close_range)
    Vkm::Test::skip("close_range is Linux's, and these headers must name it");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        refuseCall(SYS_close_range);
        CHECK(inheritsNone());
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a child program runs in the folder it is given and gets each argument whole") {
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

TEST("start() fails and says why when the folder to run in does not exist") {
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

TEST("a NUL in a program's path, its folder or an argument is refused") {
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
    // This process's input never ends, like a terminal's.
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

TEST("a child program has its own input, output and errors, even when this process's are closed") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // The pipes get the numbers that these descriptors had.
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
    // cmd.exe reads its line again: & starts another command, = splits an argument, and a backslash escapes nothing.
    const fs::path batch = scratch() / "R&D" / "args.bat";
    Vkm::Test::writeText(batch, "@echo [%1] [%2] [%3] [%4]\r\n");
    ChildProcess child;
    REQUIRE(child.start(batch, {"Tom&echo.INJECTED", "two words", "x=y", "C:\\dir\\"}));
    runToExit(child);
    const std::string output   = child.answer();
    const std::string expected = "[\"Tom&echo.INJECTED\"] [\"two words\"] [\"x=y\"] [\"C:\\dir\\\"]";
    CHECK(output.find(expected) != std::string::npos);
    CHECK(child.exitCode() == 0);

    // Quotes do not protect these from cmd.exe.
    for (const char* refused : {"100%OS%", "say \"hi\"", "two\nlines"}) {
        CHECK(!child.start(batch, {refused}));
        CHECK(!child.running());
        CHECK(child.takeOutput().find(refused) != std::string::npos);
    }
    // The system drops a dot or a space at the end of a name, so this is still a batch file. So is a file that has only the extension as its name.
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

TEST("without ComSpec, a batch file runs in the system's cmd.exe and in no other") {
#if !defined(_WIN32)
    Vkm::Test::skip("a batch file is Windows'");
#else
    // A search for the name would find a cmd.exe in this process's working folder before the system's own.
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

TEST("a batch file runs in the shell that ComSpec names, even by a very long path") {
#if !defined(_WIN32)
    Vkm::Test::skip("a batch file is Windows'");
#else
    // The listener stands in for the shell, and says where it runs. It is named once by a short path and once by one as long as MAX_PATH, in which each "." adds no folder.
    Vkm::Test::writeText(scratch() / "say.bat", "@echo from the batch\r\n");
    fs::create_directories(scratch() / "shell");
    fs::copy_file(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, scratch() / "shell" / "shell.exe");
    for (const size_t length : {size_t{0}, size_t{MAX_PATH}}) {
        fs::path shell = scratch() / "shell";
        while (shell.wstring().size() < length) shell /= ".";
        shell /= "shell.exe";
        // Windows finds the libraries it loads in the suite's folder.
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

TEST("a program in a very deep folder still finds the folder it is in") {
    // Longer than Windows' 260 characters, and shorter than the page Linux gives a path.
    fs::path deep = scratch();
    while (deep.string().size() < 300) deep /= "a_folder_further_down";
    const DeepCopy listener(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, deep);

    // Windows finds the libraries it loads in the suite's folder, and starts a program past MAX_PATH only where long paths are turned on.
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

TEST("the user's folders are the ones that the environment or the system names") {
#if defined(_WIN32)
    _putenv_s("APPDATA", "C:\\config here");
    _putenv_s("LOCALAPPDATA", "C:\\state here");
    CHECK(Vkm::Platform::userConfigDir() == fs::path("C:\\config here"));
    CHECK(Vkm::Platform::userStateDir() == fs::path("C:\\state here"));
    // No variable moves it.
    CHECK(Vkm::Platform::userDocumentsDir().is_absolute());
#else
    setenv("XDG_CONFIG_HOME", "/config here", 1);
    setenv("XDG_STATE_HOME", "/state here", 1);
    setenv("HOME", "/home/someone", 1);
    CHECK(Vkm::Platform::userConfigDir() == fs::path("/config here"));
    CHECK(Vkm::Platform::userStateDir() == fs::path("/state here"));
    CHECK(Vkm::Platform::userDocumentsDir() == fs::path("/home/someone"));

    // An unset, blank or relative variable means the folder under the home folder.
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

TEST("a process that listens for a stop is told of SIGINT, SIGTERM and SIGHUP instead of being killed") {
#if defined(_WIN32)
    Vkm::Test::skip("the signals are raised here as POSIX raises them");
#else
    for (const int stop : {SIGINT, SIGTERM, SIGHUP}) {
        const fs::path told = scratch() / ("told" + std::to_string(stop));
        const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
            // The suite itself may run under nohup.
            std::signal(stop, SIG_DFL);
            Vkm::Platform::listenForStop();
            std::raise(stop);
            if (Vkm::Platform::stopRequested()) Vkm::Test::writeText(told, "yes");
        });
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::readText(told) == "yes");
    }
#endif
}

TEST("a process that nohup started goes on when its terminal closes, though it listens for a stop") {
#if defined(_WIN32)
    Vkm::Test::skip("the signals are raised here as POSIX raises them");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // As nohup does before it starts the program.
        std::signal(SIGHUP, SIG_IGN);
        Vkm::Platform::listenForStop();
        std::raise(SIGHUP);
        CHECK(!Vkm::Platform::stopRequested());
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a process that does not listen for a stop is ended by SIGINT") {
#if defined(_WIN32)
    Vkm::Test::skip("the signals are raised here as POSIX raises them");
#else
    const pid_t child = forkChild();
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

TEST("a process that cannot hear its parent's request to stop logs it") {
#if defined(_WIN32)
    // An object of another kind already has the event's name, so the event cannot be opened.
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

TEST("an executable that asks for the discrete GPU exports what both drivers look for") {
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
