// Tests that a thread's own objects (thread_local) are destroyed in order and in time, whatever else ends first.

#include <future>
#include <thread>

#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "process_helpers.h"

using namespace Vkm::PlatformTest;

TEST("a thread's own objects are destroyed as it ends, from the last one made to the first") {
    Vkm::Platform::ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"own"}));
    runToExit(child);
    CHECK(child.exitCode() == 0);
    // The last one is the main thread's, which ends with the program.
    CHECK(child.answer() == "cbam");
}

TEST("a thread can end after the library was unloaded that gave it an object of its own") {
    Vkm::Platform::DynamicLibrary library;
    REQUIRE(library.load(builtLibrary()));
    const auto giveObject = reinterpret_cast<void (*)()>(library.symbol("vkmFixtureOwnObject"));
    REQUIRE(giveObject);

    std::promise<void> given;
    std::promise<void> unloaded;
    std::thread thread([&] {
        giveObject();
        given.set_value();
        unloaded.get_future().wait();
    });
    given.get_future().wait();
    library.unload();
    unloaded.set_value();
    thread.join();
    CHECK(!library.isLoaded());
}
