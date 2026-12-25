// Tests the flush of a file to the disk.

#include <filesystem>
#include <fstream>
#include <ios>

#include "vkm_platform/process/file_flush.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace fs = std::filesystem;

using Vkm::Platform::flushToDisk;
using Vkm::Test::countInLog;
using Vkm::Test::scratch;
using Vkm::Test::writeText;

TEST("a file is flushed while the stream that wrote it is still open, and nothing is said") {
    const fs::path path = scratch() / "save";
    std::ofstream out(path, std::ios::binary);
    out << "kept";
    out.flush();
    CHECK(flushToDisk(path));
    CHECK(countInLog("flush") == 0);
}

TEST("a file that is not there is not flushed, not made and not said") {
    const fs::path path = scratch() / "none";
    CHECK(!flushToDisk(path));
    CHECK(!flushToDisk(path / "deeper"));
    CHECK(!fs::exists(path));
    CHECK(countInLog("flush") == 0);
}

TEST("a file that this user may not open is not flushed, and the log says so") {
    const fs::path path = scratch() / "closed";
    writeText(path, "kept");
    fs::permissions(path, fs::perms::none, fs::perm_options::replace);
    const bool opens   = std::ofstream(path, std::ios::app).is_open();
    const bool flushed = flushToDisk(path);
    fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
    if (opens) Vkm::Test::skip("this user opens every file");
    CHECK(!flushed);
    CHECK(countInLog("Cannot open '" + path.string() + "' to flush it") == 1);
}

TEST("a file whose system has no flush counts as flushed") {
#if defined(_WIN32)
    Vkm::Test::skip("no file here is known to refuse the flush");
#else
    CHECK(flushToDisk("/dev/null"));
    CHECK(countInLog("flush") == 0);
#endif
}
