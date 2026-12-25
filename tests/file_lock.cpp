// Tests file claims.

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>

#if !defined(_WIN32)
    #include <signal.h>
    #include <sys/stat.h>
    #include <unistd.h>
#endif

#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/file_lock.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "process_helpers.h"

using namespace Vkm::PlatformTest;

namespace {

using Vkm::Platform::ChildProcess;
using Vkm::Platform::FileLock;
using Vkm::Test::scratch;

} // namespace

TEST("a claim on a file ends with its process, even while a child program runs on") {
#if defined(_WIN32)
    Vkm::Test::skip("the program run here is the POSIX shell");
#else
    const fs::path path    = scratch() / "claim";
    const fs::path pidFile = scratch() / "pid";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        const FileLock held(path);
        ChildProcess child;
        // The program ignores the SIGTERM it gets when this process ends, so it outlives the process that holds the claim.
        const std::string script = "trap '' TERM; echo $$ > \"$0\"; exec sleep 30";
        if (!held.held() || !child.start("/bin/sh", {"-c", script, pidFile.string()})) return;
        WAIT_FOR(!Vkm::Test::readText(pidFile).empty());
        std::abort();
    });
    REQUIRE(ended == Vkm::Test::Ended::Stopped);
    const pid_t program = static_cast<pid_t>(std::atoi(Vkm::Test::readText(pidFile).c_str()));
    REQUIRE(program > 0);
    const bool taken = FileLock(path).held();
    const bool runs  = ::kill(program, 0) == 0;
    ::kill(program, SIGKILL);
    CHECK(taken);
    CHECK(runs);
#endif
}

TEST("a second claim on a file is refused until the first is gone, even in the same process") {
    const fs::path path = scratch() / "claim";
    {
        FileLock first(path);
        REQUIRE(first.held());
        CHECK(fs::exists(path));
        const FileLock second(path);
        CHECK(!second.held());
        CHECK(second.heldElsewhere());
        const FileLock moved(std::move(first));
        CHECK(moved.held());
        CHECK(!moved.heldElsewhere());
        CHECK(!FileLock(path).held());
    }
    const FileLock again(path);
    CHECK(again.held());
    CHECK(!again.heldElsewhere());
    // Someone holds it, which is not a failure.
    CHECK(Vkm::Test::logText().empty());
}

TEST("a claim that waits is taken once the process that holds it ends, and says once that it waits") {
    const fs::path path = scratch() / "claim";
    ChildProcess holder;
    REQUIRE(holder.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"claim", path.string()}));
    REQUIRE(outputUntil(holder, "started").find("started") != std::string::npos);

    std::atomic<bool> returned{false};
    bool held = false;
    std::thread waiter([&] {
        held     = FileLock::wait(path).held();
        returned = true;
    });
    const std::string waiting = "Waiting for '" + path.string() + "'";
    WAIT_FOR(returned || Vkm::Test::countInLog(waiting) == 1);
    CHECK(!returned);
    holder.stop();
    waiter.join();
    CHECK(held);
    CHECK(Vkm::Test::countInLog(waiting) == 1);
}

TEST("a process can still read and write a file that it has claimed") {
    // A log is claimed like this: first the claim, then a logger opens the file itself and writes its first line at byte 0.
    const fs::path path = scratch() / "claim";
    const FileLock held(path);
    REQUIRE(held.held());
    Vkm::Test::writeText(path, "a line\n");
    CHECK(Vkm::Test::readText(path) == "a line\n");
}

TEST("assigning a claim over another one lets go of the file that it held") {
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

TEST("a claim on a file that cannot be opened is refused and logs why, and nobody else is said to hold it") {
    const fs::path path = scratch() / "missing" / "claim";
    const FileLock claim(path);
    CHECK(!claim.held());
    CHECK(!claim.heldElsewhere());
    CHECK(Vkm::Test::logText().find("Cannot open '" + path.string() + "' to claim it") != std::string::npos);
}

TEST("a claim that fails for any reason but another holder logs why") {
#if defined(_WIN32)
    // The null device opens like a file, but the system puts no lock on it.
    const FileLock device(fs::path("NUL"));
    if (device.held()) Vkm::Test::skip("this system's null device takes a lock");
    CHECK(!device.heldElsewhere());
    CHECK(Vkm::Test::logText().find("'NUL'") != std::string::npos);
#else
    Vkm::Test::skip("every file Linux opens here takes a flock, or is refused it for its holder");
#endif
}

TEST("a file made by a claim has the same mode as any other file of the process") {
#if defined(_WIN32)
    Vkm::Test::skip("a mode is POSIX's");
#else
    // With no umask, the mode the claim asks for shows as it is.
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

TEST("a claim on a file ends with its process, even when the process aborts") {
    const fs::path path = scratch() / "claim";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        const FileLock held(path);
        if (held.held()) std::abort();
    });
    CHECK(ended == Vkm::Test::Ended::Stopped);
    CHECK(FileLock(path).held());
}
