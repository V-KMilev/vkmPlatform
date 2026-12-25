// Tests that a thread's own objects (thread_local) are destroyed in order and in time, whatever else ends first.

#include <array>
#include <future>
#include <string>
#include <thread>

#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "process_helpers.h"

using namespace Vkm::PlatformTest;

namespace {

std::string g_destroyed;  ///< The names of the destroyed objects, in the order of their end.

struct Named {
    char name;

    ~Named() { g_destroyed += name; }
};

struct MakesAnother {
    ~MakesAnother() { thread_local const Named t_another{'c'}; }
};

} // namespace

TEST("a thread's own objects are destroyed as it ends, from the last one made to the first") {
    std::thread([] {
        thread_local const Named        t_first{'a'};
        thread_local const Named        t_second{'b'};
        thread_local const MakesAnother t_third;
    }).join();
    CHECK(g_destroyed == "cba");
}

#if defined(__MINGW32__) && !defined(__clang__)
namespace {

int g_lastRead = 0;  ///< The last value of the Large that was destroyed.

// Windows takes back a block of more than a megabyte as soon as it is freed. A destructor that comes after that ends the program.
struct Large {
    std::array<int, (2 << 20) / sizeof(int)> values{};

    ~Large() { g_lastRead = values.back(); }
};

} // namespace
#endif

TEST("a thread's own object is destroyed before its memory is freed") {
#if !defined(__MINGW32__) || defined(__clang__)
    Vkm::Test::skip("only GCC for Windows allocates a thread's own objects");
#else
    std::thread([] {
        thread_local Large t_large;
        t_large.values.back() = 7;
    }).join();
    CHECK(g_lastRead == 7);
#endif
}

TEST("an object of the main thread's own is destroyed as the program ends") {
    Vkm::Platform::ChildProcess child;
    REQUIRE(child.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"own"}));
    runToExit(child);
    CHECK(child.exitCode() == 0);
    CHECK(child.answer().find("destroyed") != std::string::npos);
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
