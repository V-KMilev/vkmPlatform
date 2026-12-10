#pragma once

// What the tests of vkm_platform/process/ share.

#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <sys/prctl.h>
    #include <unistd.h>
#endif

#include "vkm_platform/process/child_process.h"
#include "vkm_platform/process/this_process.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace Vkm::PlatformTest {

namespace fs = std::filesystem;

using Clock = std::chrono::steady_clock;

inline fs::path builtLibrary() {
    // A copy in this test's folder, so a test can change it without touching another's.
    const fs::path built = Test::scratch() / "bin" / VKM_TEST_MODULE;
    fs::create_directories(built.parent_path());
    fs::copy_file(
        Vkm::Platform::executableDir() / VKM_TEST_MODULE,
        built,
        fs::copy_options::overwrite_existing
    );
    return built;
}

// A copy of one of the suite's files, deeper in a tree than MAX_PATH. On Windows every name is given in its \\?\ form, which libstdc++'s filesystem does not add; its remove_all never ends on such a tree. The path a test gives the library has no such form, because handling it is the library's job.
class DeepCopy final {
    public:
        DeepCopy(const fs::path& file, const fs::path& folder) : m_copy(folder / file.filename()) {
            fs::path made = folder.root_path();
            for (const fs::path& name : folder.relative_path()) {
                made /= name;
                if (isFolder(made)) continue;
#if defined(_WIN32)
                REQUIRE(CreateDirectoryW(longForm(made).c_str(), nullptr));
#else
                REQUIRE(fs::create_directory(made));
#endif
                m_made.push_back(made);
            }
#if defined(_WIN32)
            REQUIRE(CopyFileW(longForm(file).c_str(), longForm(m_copy).c_str(), TRUE));
#else
            fs::copy_file(file, m_copy);
#endif
        }

        ~DeepCopy() {
#if defined(_WIN32)
            DeleteFileW(longForm(m_copy).c_str());
            for (auto folder = m_made.rbegin(); folder != m_made.rend(); ++folder) RemoveDirectoryW(longForm(*folder).c_str());
#else
            std::error_code error;
            fs::remove(m_copy, error);
            for (auto folder = m_made.rbegin(); folder != m_made.rend(); ++folder) fs::remove(*folder, error);
#endif
        }

        DeepCopy(const DeepCopy& other) = delete;
        DeepCopy& operator=(const DeepCopy& other) = delete;

        DeepCopy(DeepCopy && other) = delete;
        DeepCopy& operator=(DeepCopy && other) = delete;

    public:
        const fs::path& path() const { return m_copy; }

    private:
#if defined(_WIN32)
        static std::wstring longForm(const fs::path& at) { return L"\\\\?\\" + fs::path(at).make_preferred().wstring(); }

        static bool isFolder(const fs::path& at) {
            const DWORD attributes = GetFileAttributesW(longForm(at).c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
        }
#else
        static bool isFolder(const fs::path& at) { return fs::is_directory(at); }
#endif

    private:
        fs::path              m_copy;  ///< The copy, in the deepest folder of the tree.
        std::vector<fs::path> m_made;  ///< The folders made for it, outermost first.
};

inline std::string outputUntil(Platform::ChildProcess& child, const std::string& text) {
    std::string output;
    const auto saysItOrExited = [&] {
        output += child.takeOutput();
        return !child.running() || output.find(text) != std::string::npos;
    };
    WAIT_FOR(saysItOrExited());
    return output + child.takeOutput();
}

inline std::string runToExit(Platform::ChildProcess& child) {
    std::string output;
    const auto exited = [&] {
        output += child.takeOutput();
        return !child.running();
    };
    WAIT_FOR(exited());
    return output + child.takeOutput();
}

#if !defined(_WIN32)
// Forks. The child ends with this process, so one that hangs goes with a test that CTest ends.
inline pid_t forkChild() {
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) prctl(PR_SET_PDEATHSIG, SIGKILL);
    return child;
}

// Whether a thread of this process sleeps.
inline bool sleeps(const std::string& thread) {
    return Vkm::Test::readText("/proc/self/task/" + thread + "/status").find("State:\tS") != std::string::npos;
}
#endif

} // namespace Vkm::PlatformTest
