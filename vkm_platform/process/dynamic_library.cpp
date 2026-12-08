#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/dynamic_library.h"

#include <atomic>
#include <charconv>
#include <fstream>
#include <string>
#include <string_view>

#if !defined(_WIN32)
    #include <cerrno>
    #include <csignal>
    #include <limits>
    #include <dlfcn.h>
    #include <unistd.h>
#endif

#include "vkm_log/logger.h"

#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

namespace {

std::atomic<unsigned> g_copies{0};  ///< Numbers each copy loadCopy makes, so two of one process never share a name.

std::string copyPrefix(const std::filesystem::path& built) {
    return built.stem().string() + ".loaded.";
}

std::string copyName(const std::filesystem::path& built, unsigned n) {
#if defined(_WIN32)
    const unsigned long pid = ::GetCurrentProcessId();
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    return copyPrefix(built) + std::to_string(pid) + "." + std::to_string(n) + built.extension().string();
}

unsigned long copyOwner(std::string_view name, size_t prefixSize, size_t extensionSize) {
    if (name.size() < prefixSize + extensionSize) return 0;
    const char* const first = name.data() + prefixSize;
    const char* const last  = name.data() + name.size() - extensionSize;
    unsigned long pid = 0;
    unsigned long n   = 0;
    const auto [dot, pidError] = std::from_chars(first, last, pid);
    if (pidError != std::errc{} || dot == last || *dot != '.') return 0;
    const auto [end, nError] = std::from_chars(dot + 1, last, n);
    return nError == std::errc{} && end == last ? pid : 0;
}

bool runs(unsigned long pid) {
    // No process has id 0, and one this process may not ask after is taken to run.
#if defined(_WIN32)
    const HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return ::GetLastError() == ERROR_ACCESS_DENIED;
    const bool running = ::WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    ::CloseHandle(process);
    return running;
#else
    // kill() reads 0, and what is past pid_t's range, as a process group.
    if (pid == 0 || pid > static_cast<unsigned long>(std::numeric_limits<pid_t>::max())) return false;
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

void deleteCopy(const std::filesystem::path& copy) {
    std::error_code ec;
    std::filesystem::remove(copy, ec);
    if (ec) LOG_WARNING("Cannot delete '%s': %s", copy.string().c_str(), ec.message().c_str());
}

bool takesFile(const std::filesystem::path& copy) {
    if (!std::ofstream(copy, std::ios::binary).is_open()) return false;
    deleteCopy(copy);
    return true;
}

size_t sweepCopies(const std::filesystem::path& built) {
    namespace fs = std::filesystem;
    // A folder that is not there, or is no folder, holds no copy, and the copy that follows says why.
    std::error_code ec;
    if (!fs::is_directory(built.parent_path(), ec)) return 0;

    const std::string prefix    = copyPrefix(built);
    const fs::path    extension = built.extension();
    size_t            left      = 0;
    for (fs::directory_iterator it(built.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) != 0 || it->path().extension() != extension) continue;
        // One whose process runs, this one's too, may be between making it and loading it.
        if (runs(copyOwner(name, prefix.size(), extension.string().size()))) {
            ++left;
            continue;
        }

        // Best effort, so said at Info: on Windows another program may hold the file open.
        std::error_code held;
        fs::remove(it->path(), held);
        if (held) LOG_INFO("Cannot delete '%s': %s", it->path().string().c_str(), held.message().c_str());
    }
    if (ec) {
        const std::string why = ec.message();
        LOG_WARNING("Cannot look for copies of '%s' to delete: %s", built.string().c_str(), why.c_str());
    }
    return left;
}

} // namespace

DynamicLibrary::~DynamicLibrary() {
    unload();
}

bool DynamicLibrary::load(const std::filesystem::path& path) {
    unload();
#if defined(_WIN32)
    // c_str() is already the wide native form; nothing is converted.
    m_handle = ::LoadLibraryW(path.c_str());
    if (!m_handle) {
        LOG_ERROR("LoadLibrary failed for '%s' (error %lu)", path.string().c_str(), ::GetLastError());
        return false;
    }
#else
    // RTLD_NOW: a missing symbol fails at load. RTLD_LOCAL: a library loaded again stays apart from the one before it; it finds what it links through its own DT_NEEDED.
    m_handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!m_handle) {
        const char* err = ::dlerror();
        LOG_ERROR("dlopen failed for '%s': %s", path.c_str(), err ? err : "unknown error");
        return false;
    }
#endif
    return true;
}

bool DynamicLibrary::loadCopy(const std::filesystem::path& built) {
    namespace fs = std::filesystem;
    unload();

    // Resolved first: a copy named with no folder would be looked for in the loader's own folders, not beside its original.
    std::error_code unresolved;
    const fs::path absolute = fs::absolute(built, unresolved);
    const fs::path original = unresolved ? built : absolute;
    // A name is taken only by a copy the sweep left, one of an ended process that had this one's id among them: one name more than those is free.
    const size_t left = sweepCopies(original);

    std::error_code ec;
    fs::path copy;
    for (size_t attempt = 0; attempt <= left; ++attempt) {
        copy = original.parent_path() / copyName(original, g_copies++);
        fs::copy_file(original, copy, ec);
        if (ec != std::errc::file_exists) break;
    }

    if (!ec) {
        if (load(copy)) {
            m_copy = copy;
        } else {
            deleteCopy(copy);
        }
        return isLoaded();
    }

    // In place only from a folder that takes no file, as an installed program's: from any other the build would be locked by the library it is meant to replace. No library there, or every name held, is no folder's doing.
    std::error_code unread;
    const bool readOnly   = fs::exists(original, unread) && ec != std::errc::file_exists && !takesFile(copy);
    const std::string why = ec.message();
    const std::string at  = original.string();
    if (!readOnly) {
        LOG_ERROR("Cannot copy '%s' to load it, so it is not loaded: %s", at.c_str(), why.c_str());
        return false;
    }
    LOG_INFO("'%s' loads in place, as its folder takes no copy: %s", at.c_str(), why.c_str());
    return load(original);
}

void DynamicLibrary::unload() {
    if (m_handle) {
#if defined(_WIN32)
        ::FreeLibrary(static_cast<HMODULE>(m_handle));
#else
        // Unmaps only a library with no STB_GNU_UNIQUE symbol (built with GCC's -fno-gnu-unique), and never under Tracy, which makes dlclose a no-op. Nothing may keep a pointer into it after.
        ::dlclose(m_handle);
#endif
        m_handle = nullptr;
    }

    // After the unload, which held it locked on Windows.
    if (!m_copy.empty()) {
        deleteCopy(m_copy);
        m_copy.clear();
    }
}

void* DynamicLibrary::symbol(const char* name) const {
    if (!m_handle) return nullptr;
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(m_handle), name));
#else
    return ::dlsym(m_handle, name);
#endif
}

} // namespace Vkm::Platform
