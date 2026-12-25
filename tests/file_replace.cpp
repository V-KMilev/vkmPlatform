// Tests the rename of a file over another.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#endif

#include "vkm_platform/process/file_replace.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace fs = std::filesystem;

using namespace std::chrono_literals;

using Vkm::Platform::replaceFile;
using Vkm::Test::readText;
using Vkm::Test::scratch;
using Vkm::Test::writeText;

namespace {

constexpr auto FOR_GOOD = 24h;  ///< Longer than a test may run, so that a call that waits for nothing never returns.

} // namespace

TEST("a file is renamed over another, and to a name that no file has") {
    const fs::path from = scratch() / "new";
    const fs::path to   = scratch() / "save";
    for (const std::string text : {"first", "second"}) {
        writeText(from, text);
        CHECK(!replaceFile(from, to, 0ms));
        CHECK(readText(to) == text);
        CHECK(!fs::exists(from));
    }
    CHECK(replaceFile(from, to, FOR_GOOD) == std::errc::no_such_file_or_directory);
    CHECK(readText(to) == "second");
}

TEST("a folder in the way is refused at once by its name, and both stay") {
    const fs::path from = scratch() / "new";
    const fs::path to   = scratch() / "save";
    writeText(from, "new");
    fs::create_directories(to);
    CHECK(replaceFile(from, to, FOR_GOOD) == std::errc::is_a_directory);
    CHECK(readText(from) == "new");
    CHECK(fs::is_directory(to));
}

TEST("a read-only file in the way is refused at once on Windows by its name, and both stay") {
#if defined(_WIN32)
    const fs::path from = scratch() / "new";
    const fs::path to   = scratch() / "save";
    writeText(from, "new");
    writeText(to, "old");
    fs::permissions(to, fs::perms::owner_read, fs::perm_options::replace);
    const std::error_code refused = replaceFile(from, to, FOR_GOOD);
    const std::string kept = readText(to);
    fs::permissions(to, fs::perms::owner_all, fs::perm_options::replace);
    CHECK(refused.value() == ERROR_FILE_READ_ONLY);
    CHECK(kept == "old");
    CHECK(readText(from) == "new");
#else
    Vkm::Test::skip("only Windows keeps a read-only file from being replaced");
#endif
}

TEST("a file that a program has open is replaced on Windows once it is closed, and refused as held when that takes too long") {
#if defined(_WIN32)
    const fs::path from = scratch() / "new";
    const fs::path to   = scratch() / "save";
    // The target first, then the new file, as a virus scanner opens it.
    for (const fs::path& open : {to, from}) {
        writeText(from, "new");
        writeText(to, "old");
        auto held = std::make_unique<std::ifstream>(open);
        REQUIRE(held->is_open());
        CHECK(replaceFile(from, to, 0ms).value() == ERROR_SHARING_VIOLATION);
        CHECK(readText(to) == "old");
        CHECK(readText(from) == "new");

        std::thread closing([&] {
            std::this_thread::sleep_for(50ms);
            held.reset();
        });
        const std::error_code refused = replaceFile(from, to, FOR_GOOD);
        closing.join();
        CHECK(!refused);
        CHECK(readText(to) == "new");
        CHECK(!fs::exists(from));
    }
#else
    Vkm::Test::skip("only Windows keeps an open file from being replaced");
#endif
}

TEST("a file that is open to be flushed is replaced on Windows without a wait, and its reader goes on in the old one") {
#if defined(_WIN32)
    const fs::path from = scratch() / "new";
    const fs::path to   = scratch() / "save";
    DWORD can = 0;
    ::GetVolumeInformationW(to.root_path().c_str(), nullptr, 0, nullptr, nullptr, &can, nullptr, 0);
    if ((can & FILE_SUPPORTS_POSIX_UNLINK_RENAME) == 0) Vkm::Test::skip("this file system replaces no open file");
    writeText(from, "new");
    writeText(to, "old");
    const HANDLE held = ::CreateFileW(
        to.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    REQUIRE(held != INVALID_HANDLE_VALUE);
    const std::error_code refused = replaceFile(from, to, 0ms);
    char text[4] = {};
    DWORD read = 0;
    ::ReadFile(held, text, 3, &read, nullptr);
    ::CloseHandle(held);
    CHECK(!refused);
    CHECK(std::string(text) == "old");
    CHECK(readText(to) == "new");
#else
    Vkm::Test::skip("only Windows keeps an open file from being replaced");
#endif
}
