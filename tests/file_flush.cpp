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

TEST("a file is flushed while its stream is still open, and a missing one is not made") {
    const fs::path path = scratch() / "save";
    std::ofstream out(path, std::ios::binary);
    out << "kept";
    out.flush();
    CHECK(flushToDisk(path));

    const fs::path missing = scratch() / "missing";
    CHECK(!flushToDisk(missing));
    CHECK(!flushToDisk(missing / "deeper"));
    CHECK(!fs::exists(missing));
    CHECK(countInLog("flush") == 0);
}
