// Tests child programs, and this process's folders and its stop.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <cstddef>
    #include <iterator>
    #include <linux/filter.h>
    #include <linux/seccomp.h>
    #include <poll.h>
    #include <signal.h>
    #include <sys/prctl.h>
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

TEST("start() fails and gives the system's reason when there is no such program or folder to run in") {
#if defined(_WIN32)
    const int notFound = ERROR_FILE_NOT_FOUND;
#else
    const int notFound = ENOENT;
#endif
    const std::string reason = std::system_category().message(notFound);
    ChildProcess child;
    CHECK(!child.start(scratch() / "no such program", {}));
    CHECK(!child.running());
    CHECK(child.exitCode() == -1);
    CHECK(child.takeOutput().find(reason) != std::string::npos);

    const fs::path nowhere = scratch() / "nowhere";
    CHECK(!child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"where"}, nowhere));
    CHECK(!child.running());
    const std::string output = child.takeOutput();
    CHECK(output.find(" in " + nowhere.string() + ": ") != std::string::npos);
#if !defined(_WIN32)
    CHECK(output.find(reason) != std::string::npos);
#endif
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

TEST("a program is looked for from this process's working folder, and nowhere else") {
    const fs::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
    const fs::path before   = fs::current_path();
    ChildProcess child;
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

    // The program runs in another folder. It starts a copy of itself by its argv[0], from there, and the copy writes the file.
    const fs::path finished = scratch() / "finished.txt";
    REQUIRE(child.start(fs::relative(listener, before), {"leave", finished.string()}, scratch()));
    CHECK(outputUntil(child, "started").find("started") != std::string::npos);
    WAIT_FOR(!Vkm::Test::readText(finished).empty());
    CHECK(Vkm::Test::readText(finished) == "finished");
    child.stop();

#if defined(_WIN32)
    // cmd.exe would look for a batch file from the folder it runs in.
    const fs::path batch = scratch() / "sub" / "hello.bat";
    Vkm::Test::writeText(batch, "@echo hello\r\n");
    fs::create_directories(scratch() / "elsewhere");
    REQUIRE(child.start(fs::relative(batch, before), {}, scratch() / "elsewhere"));
    runToExit(child);
    CHECK(child.answer().find("hello") != std::string::npos);
#endif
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
    const std::string said  = withoutReturns(runToExit(child));
    const std::string whole = std::string(1 << 20, 'x') + "last\n";
    CHECK(child.exitCode() == 0);
    CHECK(said == whole);
    CHECK(withoutReturns(child.answer()) == whole);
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

TEST("a program hears its signals, whatever was ignored or blocked where it started") {
#if defined(_WIN32)
    Vkm::Test::skip("signals are POSIX's");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // All of it passes through exec. The host here ignores SIGPIPE, as a server does. A program that did not hear SIGTERM would be ended only after the grace.
        std::signal(SIGPIPE, SIG_IGN);
        std::signal(SIGTERM, SIG_IGN);
        sigset_t blocked;
        sigemptyset(&blocked);
        sigaddset(&blocked, SIGUSR1);
        sigaddset(&blocked, SIGTERM);
        REQUIRE(sigprocmask(SIG_BLOCK, &blocked, nullptr) == 0);
        ChildProcess child;
        REQUIRE(child.start("/bin/cat", {"/proc/self/status"}));
        runToExit(child);
        // Each is a signal mask in hex.
        const std::string answer = child.answer();
        const auto mask = [&](const std::string& field) {
            const size_t at = answer.find(field + ":");
            return at == std::string::npos ? ~0ull : std::strtoull(answer.c_str() + at + field.size() + 1, nullptr, 16);
        };
        CHECK(mask("SigBlk") == 0);
        CHECK(mask("SigIgn") == 0);
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("a child program inherits no handle but its own three") {
    CHECK(inheritsNone());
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

TEST("a program that is talked with answers while it runs, however much it is told at once") {
    ChildProcess child(LONG_GRACE);
    CHECK(!child.write("nobody\n"));
    REQUIRE(child.converse(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"echo"}));
    std::string answered;
    const auto answers = [&](const std::string& line) {
        answered += child.takeAnswer();
        return withoutReturns(answered) == "heard " + line + "\n";
    };
    // The longest is more than the system holds for a program that does not read.
    for (const size_t length : {5u, 1u << 20}) {
        const std::string line(length, 'x');
        answered.clear();
        REQUIRE(child.write(line + "\n"));
        WAIT_FOR(answers(line));
        CHECK(child.running());
    }
}

TEST("a write to a program that does not read fails at the grace, and one to a program that has exited at once") {
    ChildProcess deaf(std::chrono::milliseconds(100));
    REQUIRE(deaf.converse(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"deaf"}));
    CHECK(!deaf.write(std::string(1 << 20, 'x')));
    // The program holds a part of that, so nothing may follow it.
    CHECK(!deaf.write("x"));
    CHECK(deaf.running());

    ChildProcess gone(LONG_GRACE);
    REQUIRE(gone.converse(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"input"}));
    REQUIRE(gone.write("a line"));
    runToExit(gone);
    CHECK(withoutReturns(gone.answer()) == "read\n");
    CHECK(!gone.write(std::string(1 << 20, 'x')));
}

TEST("a batch file gets each argument whole, or does not start") {
#if !defined(_WIN32)
    Vkm::Test::skip("a batch file is Windows'");
#else
    // cmd.exe reads its line again: & starts another command, = splits an argument, and a backslash escapes nothing. The program that a batch file hands its words to reads one before a quote as an escape, so those at the end come doubled.
    const fs::path batch = scratch() / "R&D" / "args.bat";
    Vkm::Test::writeText(batch, "@echo [%1] [%2] [%3] [%4]\r\n");
    ChildProcess child;
    REQUIRE(child.start(batch, {"Tom&echo.INJECTED", "two words", "x=y", "C:\\dir\\"}));
    runToExit(child);
    const std::string output   = child.answer();
    const std::string expected = "[\"Tom&echo.INJECTED\"] [\"two words\"] [\"x=y\"] [\"C:\\dir\\\\\"]";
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

TEST("a process that listens for a stop is told of the signals that would end it") {
#if defined(_WIN32)
    Vkm::Test::skip("the signals are raised here as POSIX raises them");
#else
    struct Row {
        const char* name;
        int         signal;
        void        (*before)(int);
        const char* told;
    };
    // The suite itself may run under nohup, so each row sets what its signal does before.
    const Row rows[] = {
        {"SIGINT",             SIGINT,  SIG_DFL, "yes"},
        {"SIGTERM",            SIGTERM, SIG_DFL, "yes"},
        {"SIGHUP",             SIGHUP,  SIG_DFL, "yes"},
        {"SIGHUP under nohup", SIGHUP,  SIG_IGN, "no"},
    };
    for (const Row& row : rows) {
        std::printf("  %s\n", row.name);
        const fs::path told = scratch() / row.name;
        const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
            std::signal(row.signal, row.before);
            Vkm::Platform::listenForStop();
            std::raise(row.signal);
            Vkm::Test::writeText(told, Vkm::Platform::stopRequested() ? "yes" : "no");
        });
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::readText(told) == row.told);
    }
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
