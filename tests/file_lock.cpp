// Tests file claims.

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <utility>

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

TEST("a claim says whether it holds its file or another claim does, even one of the same process") {
    const fs::path path  = scratch() / "claim";
    const fs::path other = scratch() / "other";
    {
        FileLock first(path);
        REQUIRE(first.held());
        CHECK(fs::exists(path));
        // A log is claimed like this: first the claim, then a logger opens the file itself and writes its first line at byte 0.
        Vkm::Test::writeText(path, "a line\n");
        CHECK(Vkm::Test::readText(path) == "a line\n");
        const FileLock second(path);
        CHECK(!second.held());
        CHECK(second.heldElsewhere());

        // A claim that moves keeps its file, and lets go of the one that it is assigned over.
        FileLock moved(std::move(first));
        CHECK(moved.held());
        CHECK(!moved.heldElsewhere());
        CHECK(!FileLock(path).held());
        FileLock assigned(other);
        REQUIRE(assigned.held());
        assigned = std::move(moved);
        CHECK(assigned.held());
        CHECK(FileLock(other).held());
        CHECK(!FileLock(path).held());
    }
    const FileLock again(path);
    CHECK(again.held());
    CHECK(!again.heldElsewhere());
    // Someone holds it, which is not a failure.
    CHECK(Vkm::Test::logText().empty());

    // Nobody holds a file that cannot be opened.
    const fs::path nowhere = scratch() / "missing" / "claim";
    const FileLock refused(nowhere);
    CHECK(!refused.held());
    CHECK(!refused.heldElsewhere());
    CHECK(Vkm::Test::countInLog("Cannot open '" + nowhere.string() + "' to claim it") == 1);
}

TEST("a claim ends with its process, and one that waits for it is taken then") {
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
    // The listener never checks for a stop, so this ends it while it still holds the claim.
    holder.stop();
    waiter.join();
    CHECK(held);
    CHECK(Vkm::Test::countInLog(waiting) == 1);
}
