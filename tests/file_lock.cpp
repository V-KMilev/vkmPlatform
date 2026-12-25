// Tests file claims.

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>

#if !defined(_WIN32)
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

TEST("a claim on a file ends with its process, even when the process aborts") {
    const fs::path path = scratch() / "claim";
    const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
        const FileLock held(path);
        if (held.held()) std::abort();
    });
    CHECK(ended == Vkm::Test::Ended::Stopped);
    CHECK(FileLock(path).held());
}
