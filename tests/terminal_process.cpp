// A program in a terminal of its own.

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "vkm_platform/process/terminal_process.h"

#include "process_helpers.h"

using Vkm::Platform::TerminalProcess;

namespace {

using namespace std::chrono_literals;

using Vkm::PlatformTest::Clock;

constexpr std::chrono::milliseconds LONG_GRACE{60000};  ///< What ends sooner did not wait for it.

void setVariable(const char* name, const char* value) {
#if defined(_WIN32)
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

// A program in a terminal, and all that it wrote so far.
struct Shown {
    TerminalProcess process{LONG_GRACE};
    std::string     text;

    // The suite's own program, once it takes orders.
    bool startListener(const std::vector<std::pair<std::string, std::string>>& environment = {}) {
        const std::filesystem::path listener = Vkm::Platform::executableDir() / VKM_TEST_LISTENER;
        return process.start(listener, {"terminal"}, {}, {100, 30}, environment) && has("size ");
    }

    bool has(const std::string& wanted) {
        const auto hasItOrEnded = [&] {
            for (std::string bytes; !(bytes = process.takeOutput()).empty();) text += bytes;
            return !process.running() || text.find(wanted) != std::string::npos;
        };
        WAIT_FOR(hasItOrEnded());
        return text.find(wanted) != std::string::npos;
    }

    void untilItEnds() {
        const auto ended = [&] {
            text += process.takeOutput();
            return !process.running();
        };
        WAIT_FOR(ended());
    }
};

} // namespace

TEST("a program in a terminal of its own knows that it is one, has the size it was given, and gets what is typed, and its last words and exit code are given") {
    Shown shown;
    REQUIRE(shown.startListener());
    CHECK(shown.process.running());
    CHECK(shown.text.find("in a terminal") != std::string::npos);
    CHECK(shown.has("size 100x30"));
    shown.process.write("hello\r");
    CHECK(shown.has("heard hello"));
    shown.process.write("end\r");
    shown.untilItEnds();
    CHECK(shown.text.find("last words") != std::string::npos);
    CHECK(shown.process.exitCode() == 4);
}

TEST("a program hears of its terminal's new size") {
#if defined(_WIN32)
    if (GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) Vkm::Test::skip("Wine tells no program of a new size");
#endif
    Shown shown;
    REQUIRE(shown.startListener());
    shown.process.resize({61, 17});
    CHECK(shown.has("size 61x17"));
}

TEST("a program that cannot start in a terminal says why") {
    TerminalProcess process;
    CHECK(!process.start(Vkm::Test::scratch() / "nobody", {}, {}, {80, 24}));
    CHECK(!process.running());
    CHECK(process.takeOutput().find("nobody") != std::string::npos);
    CHECK(process.takeOutput().empty());
}

TEST("a program in a terminal gets the variables it is given, and loses those that are taken out") {
    setVariable("VKM_KEPT", "kept");
    setVariable("VKM_CHANGED", "before");
    setVariable("VKM_OUT", "out");
    Shown shown;
    REQUIRE(shown.startListener({{"VKM_CHANGED", "after"}, {"VKM_OUT", ""}, {"VKM_NEW", "new"}}));
    shown.process.write("tell VKM_KEPT\rtell VKM_CHANGED\rtell VKM_OUT\rtell VKM_NEW\rend\r");
    shown.untilItEnds();
    for (const char* told : {"VKM_KEPT is kept", "VKM_CHANGED is after", "VKM_OUT is gone", "VKM_NEW is new"}) CHECK(shown.text.find(told) != std::string::npos);
}

TEST("a program is held back while nobody takes what it writes, and all of it arrives") {
    const std::filesystem::path done = Vkm::Test::scratch() / "done";
    Shown shown;
    REQUIRE(shown.startListener());
    shown.process.write("flood " + done.string() + "\r");
    std::this_thread::sleep_for(300ms);
    CHECK(!std::filesystem::exists(done));
    CHECK(shown.has("39999"));
    size_t at = 0;
    for (int number = 10000; number < 40000 && at != std::string::npos; ++number) at = shown.text.find(std::to_string(number), at);
    CHECK(at != std::string::npos);
}

TEST("a paste that is longer than a terminal holds reaches the program whole, and no call waits for it") {
    const std::filesystem::path go   = Vkm::Test::scratch() / "go";
    const std::filesystem::path kept = Vkm::Test::scratch() / "kept";
    std::string typed;
    std::string expected;
    for (int number = 0; number < 1000; ++number) {
        const std::string line = "pasted " + std::to_string(number) + " " + std::string(150, 'x');
        typed    += line + "\r";
        expected += line + "\n";
    }
    Shown shown;
    REQUIRE(shown.startListener());
    // The program reads no more until the file is there.
    shown.process.write("wait " + go.string() + "\r" + typed + "keep " + kept.string() + "\rend\r");
#if !defined(_WIN32)
    // The console of Windows goes on taking what is typed.
    CHECK(shown.process.unsent() > 0);
#endif
    Vkm::Test::writeText(go, "go");
    shown.untilItEnds();
    CHECK(Vkm::Test::readText(kept) == expected);
}

TEST("Ctrl+C ends a program in a terminal, Backspace takes a whole letter and Ctrl+S does not stop the terminal, wherever this process was started") {
#if defined(_WIN32)
    SetConsoleCtrlHandler(nullptr, TRUE);
#else
    std::signal(SIGINT, SIG_IGN);
#endif
    Shown shown;
    REQUIRE(shown.startListener());
    shown.process.write("\x13\r" "a\xD0\x96\x7F" "b\r");
    CHECK(shown.has("heard ab"));
    shown.process.write("\x03");
    shown.untilItEnds();
}

TEST("closing its terminal ends a program at once, and a browser that it opened goes on") {
    const std::filesystem::path written = Vkm::Test::scratch() / "written";
    Shown shown;
    REQUIRE(shown.startListener());
    shown.process.write("open " + written.string() + "\r");
    REQUIRE(shown.has("it is open"));
    const Clock::time_point begun = Clock::now();
    shown.process.stop();
    CHECK(Clock::now() - begun < LONG_GRACE);
    CHECK(!shown.process.running());
    CHECK(shown.process.exitCode() == -1);
    WAIT_FOR(Vkm::Test::readText(written) == "finished");
}

#if !defined(_WIN32)

TEST("closing a shell's terminal ends what runs in front in it, and a program that does not listen is ended after the grace") {
    const std::filesystem::path told = Vkm::Test::scratch() / "told";
    Shown shell;
    REQUIRE(shell.process.start("/bin/bash", {"--norc", "-i"}, {}, {80, 24}));
    shell.process.write("sh -c 'echo $$ > " + told.string() + "; exec sleep 100'\r");
    const auto runs = [&] {
        shell.text += shell.process.takeOutput();
        return Vkm::Test::readText(told).find('\n') != std::string::npos;
    };
    WAIT_FOR(runs());
    const pid_t inFront = static_cast<pid_t>(std::stoi(Vkm::Test::readText(told)));
    CHECK(kill(inFront, 0) == 0);
    shell.process.stop();
    WAIT_FOR(kill(inFront, 0) != 0);

    Shown deaf{TerminalProcess(200ms), {}};
    REQUIRE(deaf.process.start("/bin/sh", {"-c", "trap '' HUP TERM; echo $$.; while :; do sleep 0.01; done"}, {}, {80, 24}));
    REQUIRE(deaf.has("."));
    const pid_t program = static_cast<pid_t>(std::stoi(deaf.text));
    const Clock::time_point begun = Clock::now();
    deaf.process.stop();
    CHECK(Clock::now() - begun >= 200ms);
    CHECK(kill(program, 0) != 0);
}

TEST("the end of a program is noticed, and its last words are given, even while something it started holds the terminal") {
    for (int run = 0; run < 50; ++run) {
        Shown shown;
        const std::string script = "trap '' HUP; sleep 100 & echo $!; seq 2000; echo last words; exit 7";
        REQUIRE(shown.process.start("/bin/sh", {"-c", script}, {}, {80, 24}));
        shown.untilItEnds();
        CHECK(shown.text.find("last words\r\n") == shown.text.size() - 12);
        CHECK(shown.process.exitCode() == 7);
        kill(static_cast<pid_t>(std::stoi(shown.text)), SIGKILL);
    }
}

TEST("a program in a terminal ends with the process that started it") {
    const std::filesystem::path told = Vkm::Test::scratch() / "told";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        Shown shown;
        REQUIRE(shown.process.start("/bin/sh", {"-c", "echo $$ > " + told.string() + "; echo told; sleep 100"}, {}, {80, 24}));
        CHECK(shown.has("told"));
        raise(SIGKILL);
    });
    CHECK(ended != Vkm::Test::Ended::Returned);
    const pid_t program = static_cast<pid_t>(std::stoi(Vkm::Test::readText(told)));
    WAIT_FOR(kill(program, 0) != 0);
}

#endif
