// Tests the deletion of a file.

#include <filesystem>
#include <string>
#include <system_error>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#endif

#include "vkm_platform/process/file_remove.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace fs = std::filesystem;

using Vkm::Platform::removeFile;
using Vkm::Test::readText;
using Vkm::Test::scratch;
using Vkm::Test::writeText;

TEST("a file is deleted once, one that is not there is no error, and one that cannot be deleted says so") {
    const fs::path file = scratch() / "save";
    writeText(file, "old");
    std::error_code ec = std::make_error_code(std::errc::io_error);
    CHECK(removeFile(file, ec));
    CHECK(!ec);
    CHECK(!fs::exists(file));
    CHECK(!removeFile(file, ec));
    CHECK(!ec);

    writeText(scratch() / "folder" / "save", "old");
    CHECK(!removeFile(scratch() / "folder", ec));
    CHECK(ec);
    CHECK(readText(scratch() / "folder" / "save") == "old");
}

TEST("the name of a file that is open to be flushed is free at once on Windows, and its reader goes on in the old one") {
#if defined(_WIN32)
    const fs::path file = scratch() / "save";
    DWORD can = 0;
    ::GetVolumeInformationW(file.root_path().c_str(), nullptr, 0, nullptr, nullptr, &can, nullptr, 0);
    if ((can & FILE_SUPPORTS_POSIX_UNLINK_RENAME) == 0) Vkm::Test::skip("this file system keeps the name of an open file");
    writeText(file, "old");
    const HANDLE held = ::CreateFileW(
        file.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    REQUIRE(held != INVALID_HANDLE_VALUE);
    std::error_code ec;
    const bool removed = removeFile(file, ec);
    const bool there   = fs::exists(file);
    writeText(file, "new");
    char text[4] = {};
    DWORD read = 0;
    ::ReadFile(held, text, 3, &read, nullptr);
    ::CloseHandle(held);
    CHECK(removed);
    CHECK(!there);
    CHECK(std::string(text) == "old");
    CHECK(readText(file) == "new");
#else
    Vkm::Test::skip("only Windows keeps the name of an open file");
#endif
}
