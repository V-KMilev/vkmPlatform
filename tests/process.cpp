// Processes: a file's claim and this process's folders.

#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <sys/stat.h>
#endif

#include "vkm_platform/process/discrete_gpu.h"
#include "vkm_platform/process/file_lock.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

// As every executable that draws writes it: nothing here, the two exports on Windows.
VKM_PLATFORM_PREFER_DISCRETE_GPU()

namespace {

namespace fs = std::filesystem;

using Vkm::Platform::FileLock;
using Vkm::Test::scratch;

} // namespace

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
