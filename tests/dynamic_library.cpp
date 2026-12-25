// Tests dynamic libraries and their copies.

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <dlfcn.h>
    #include <sys/stat.h>
    #include <unistd.h>
#endif

#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "process_helpers.h"

using namespace Vkm::PlatformTest;

namespace {

using Vkm::Platform::ChildProcess;
using Vkm::Platform::DynamicLibrary;
using Vkm::Test::scratch;

using Answer = int (*)();

unsigned long processId() {
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return static_cast<unsigned long>(getpid());
#endif
}

int answerOf(const DynamicLibrary& library) {
    const auto answer = reinterpret_cast<Answer>(library.symbol("vkmFixtureAnswer"));
    return answer ? answer() : -1;
}

std::vector<std::string> namesIn(const fs::path& folder) {
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(folder)) {
        names.push_back(entry.path().filename().string());
    }
    std::sort(names.begin(), names.end());
    return names;
}

} // namespace

TEST("a dynamic library loads, gives its symbols and unloads") {
    const fs::path built = builtLibrary();
    DynamicLibrary library;
    CHECK(!library.isLoaded());
    CHECK(library.symbol("vkmFixtureAnswer") == nullptr);
    REQUIRE(library.load(built));
    CHECK(library.isLoaded());
    CHECK(answerOf(library) == 42);
    CHECK(library.symbol("noSuchSymbol") == nullptr);
    library.unload();
    library.unload();
    CHECK(!library.isLoaded());
    CHECK(library.symbol("vkmFixtureAnswer") == nullptr);

    DynamicLibrary missing;
    CHECK(!missing.load(scratch() / "missing.so"));
    CHECK(Vkm::Test::logText().find("missing.so") != std::string::npos);
}

TEST("a library loaded as a copy leaves its original free to be rewritten") {
    const fs::path built = builtLibrary();
    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    CHECK(library.isLoaded());
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()).size() == 2u);

    // As a rebuild does.
    Vkm::Test::writeText(built, "not a library any more");
    CHECK(Vkm::Test::readText(built) == "not a library any more");
    CHECK(answerOf(library) == 42);
#if defined(_WIN32)
    CHECK(fs::remove(built));
#endif
}

TEST("a library named without a folder is copied and loaded from the working folder") {
    const fs::path built   = builtLibrary();
    const fs::path working = fs::current_path();
    fs::current_path(built.parent_path());
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built.filename());
    fs::current_path(working);
    REQUIRE(loaded);
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()).size() == 2u);
#if !defined(_WIN32)
    // An empty entry in the library path makes a search look in this folder. The library was loaded by its absolute path.
    Dl_info loadedFrom{};
    REQUIRE(::dladdr(library.symbol("vkmFixtureAnswer"), &loadedFrom) != 0);
    CHECK(fs::path(loadedFrom.dli_fname).is_absolute());
#endif
}

TEST("a copy finds a free name, however many copies an ended process left") {
    // These are the names loadCopy() tries in turn, from the first.
    constexpr size_t LEFT = 40;
    const fs::path built = builtLibrary();
    const std::string copy = built.stem().string() + ".loaded." + std::to_string(processId()) + ".";
    for (size_t n = 0; n < LEFT; ++n) {
        Vkm::Test::writeText(built.parent_path() / (copy + std::to_string(n) + built.extension().string()), "left");
    }

    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()).size() == LEFT + 2);
    library.unload();
    CHECK(namesIn(built.parent_path()).size() == LEFT + 1);
}

TEST("a library is loaded in place only when its folder takes no copy") {
    // The library is missing, which has nothing to do with the folder, so nothing is loaded in place.
    DynamicLibrary refused;
    CHECK(!refused.loadCopy(scratch() / "bin" / "libnothing.so"));
    CHECK(!refused.isLoaded());
    CHECK(Vkm::Test::logText().find("libnothing.so") != std::string::npos);

#if defined(_WIN32)
    Vkm::Test::skip("a folder is made read-only here by its POSIX mode");
#else
    const fs::path built = builtLibrary();
    REQUIRE(::chmod(built.parent_path().c_str(), 0555) == 0);
    const bool writable = ::access(built.parent_path().c_str(), W_OK) == 0;
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    ::chmod(built.parent_path().c_str(), 0755);
    if (writable) Vkm::Test::skip("this user writes into a read-only folder");
    CHECK(loaded);
    CHECK(answerOf(library) == 42);
    CHECK(namesIn(built.parent_path()) == std::vector<std::string>{built.filename().string()});
    CHECK(Vkm::Test::logText().find("loads in place") != std::string::npos);
    library.unload();
    CHECK(fs::exists(built));
#endif
}

TEST("a library that cannot be read is refused and not loaded in place") {
    const fs::path built = builtLibrary();
#if defined(_WIN32)
    // Shared with nobody, as a linker holds what it writes.
    const HANDLE writer = CreateFileW(
        built.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    REQUIRE(writer != INVALID_HANDLE_VALUE);
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    CloseHandle(writer);
#else
    REQUIRE(::chmod(built.c_str(), 0) == 0);
    const bool readable = ::access(built.c_str(), R_OK) == 0;
    DynamicLibrary library;
    const bool loaded = library.loadCopy(built);
    ::chmod(built.c_str(), 0755);
    if (readable) Vkm::Test::skip("this user reads a file whose mode lets nobody read it");
#endif
    CHECK(!loaded);
    CHECK(!library.isLoaded());
    CHECK(Vkm::Test::logText().find("is not loaded") != std::string::npos);
    CHECK(namesIn(built.parent_path()) == std::vector<std::string>{built.filename().string()});
}

TEST("loading a copy deletes the copies that an ended process left, and nothing else") {
    const fs::path built  = builtLibrary();
    const fs::path folder = built.parent_path();
    const std::string stem      = built.stem().string();
    const std::string extension = built.extension().string();
    for (const std::string& name : {stem + ".loaded.0" + extension, stem + ".loaded.17" + extension}) {
        fs::copy_file(built, folder / name);
    }
    Vkm::Test::writeText(folder / (stem + ".loaded.notes.txt"), "kept");
    Vkm::Test::writeText(folder / ("other.loaded.3" + extension), "kept");
    Vkm::Test::writeText(folder / (stem + extension + ".bak"), "kept");

    DynamicLibrary library;
    REQUIRE(library.loadCopy(built));
    library.unload();
    const std::vector<std::string> expected = [&] {
        std::vector<std::string> names = {
            built.filename().string(),
            stem + ".loaded.notes.txt",
            "other.loaded.3" + extension,
            stem + extension + ".bak",
        };
        std::sort(names.begin(), names.end());
        return names;
    }();
    CHECK(namesIn(folder) == expected);
}

TEST("loading a copy keeps the copies of the processes that still run") {
    // The listener never checks for a stop, so stop() ends it with the copy still loaded.
    const fs::path built  = builtLibrary();
    const fs::path folder = built.parent_path();
    ChildProcess other;
    REQUIRE(other.start(Vkm::Platform::executableDir() / VKM_TEST_LISTENER, {"load", built.string()}));
    REQUIRE(outputUntil(other, "started").find("started") != std::string::npos);
    DynamicLibrary mine;
    REQUIRE(mine.loadCopy(built));
    DynamicLibrary again;
    REQUIRE(again.loadCopy(built));
    CHECK(namesIn(folder).size() == 4u);
    // Deleting these copies was not even tried: on Windows the failure would be logged.
    CHECK(Vkm::Test::logText().empty());
    CHECK(answerOf(mine) == 42);

    other.stop();
    mine.unload();
    again.unload();
    CHECK(namesIn(folder).size() == 2u);
    REQUIRE(mine.loadCopy(built));
    mine.unload();
    CHECK(namesIn(folder) == std::vector<std::string>{built.filename().string()});
}
