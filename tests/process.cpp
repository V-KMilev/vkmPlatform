// Processes: this process's folders.

#include <cstdlib>
#include <filesystem>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#endif

#include "vkm_platform/process/discrete_gpu.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

// As every executable that draws writes it: nothing here, the two exports on Windows.
VKM_PLATFORM_PREFER_DISCRETE_GPU()

namespace {

namespace fs = std::filesystem;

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
