#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/dynamic_library.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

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

std::atomic<unsigned> g_copies{0};  ///< Numbers the copies this process makes.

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
    // No process has id 0. A process this one may not ask about is taken to be running.
#if defined(_WIN32)
    const HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return ::GetLastError() == ERROR_ACCESS_DENIED;
    const bool running = ::WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    ::CloseHandle(process);
    return running;
#else
    // kill() reads 0 as this process's group, and a number past pid_t's range could come out negative, which names a group too.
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
    // A library whose folder is missing has no copies beside it. Copying the library then reports why.
    std::error_code ec;
    if (!fs::is_directory(built.parent_path(), ec)) return 0;

    const std::string prefix    = copyPrefix(built);
    const fs::path    extension = built.extension();
    size_t            left      = 0;
    for (fs::directory_iterator it(built.parent_path(), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) != 0 || it->path().extension() != extension) continue;
        // It may be between making its copy and loading it.
        if (runs(copyOwner(name, prefix.size(), extension.string().size()))) {
            ++left;
            continue;
        }

        // On Windows another program may hold the file open.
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

#if defined(_WIN32)
std::vector<std::string> importsOf(const std::filesystem::path& library) {
    // Mapped alone: nothing of it runs, and nothing that it needs is loaded.
    const HMODULE file = ::LoadLibraryExW(library.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!file) return {};

    // The lowest bits of such a handle say how the file is mapped, and the rest is its address.
    const char* const image = reinterpret_cast<const char*>(reinterpret_cast<uintptr_t>(file) & ~uintptr_t{3});
    const auto& dos    = *reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    const auto& header = reinterpret_cast<const IMAGE_NT_HEADERS*>(image + dos.e_lfanew)->OptionalHeader;
    const DWORD table = header.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;

    std::vector<std::string> names;
    if (header.Magic == IMAGE_NT_OPTIONAL_HDR_MAGIC && table != 0) {
        const auto* import = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(image + table);
        for (; import->Name != 0; ++import) names.emplace_back(image + import->Name);
    }
    ::FreeLibrary(file);
    return names;
}

std::string missingFor(const std::filesystem::path& library) {
    std::vector<std::filesystem::path> there = {library};
    for (size_t i = 0; i < there.size(); ++i) {
        for (const std::string& name : importsOf(there[i])) {
            const std::filesystem::path beside = library.parent_path() / name;
            std::error_code ec;
            if (std::filesystem::exists(beside, ec)) {
                if (std::find(there.begin(), there.end(), beside) == there.end()) there.push_back(beside);
                continue;
            }
            const HMODULE found = ::LoadLibraryExA(name.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (!found) return name;
            ::FreeLibrary(found);
        }
    }
    return {};
}
#endif

} // namespace

DynamicLibrary::~DynamicLibrary() {
    unload();
}

bool DynamicLibrary::load(const std::filesystem::path& path) {
    unload();
#if defined(_WIN32)
    // Windows looks beside the library for what it needs only when it gets a whole path, with backslashes.
    std::error_code unresolved;
    const std::filesystem::path whole = std::filesystem::absolute(path, unresolved).make_preferred();
    m_handle = ::LoadLibraryExW(whole.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!m_handle) {
        const DWORD error = ::GetLastError();
        const std::string missing = error == ERROR_MOD_NOT_FOUND ? missingFor(whole) : std::string();
        const std::string why = missing.empty() ? missing : ": it needs '" + missing + "', which is not there";
        LOG_ERROR("LoadLibrary failed for '%s' (error %lu)%s", path.string().c_str(), error, why.c_str());
        return false;
    }
#else
    // RTLD_NOW makes a missing symbol fail at the load. RTLD_LOCAL keeps a library that is loaded again apart from the one before.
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

    // The loader looks for a name without a folder in folders of its own, not beside the original.
    std::error_code unresolved;
    const fs::path absolute = fs::absolute(built, unresolved);
    const fs::path original = unresolved ? built : absolute;
    // Only a copy the sweep left can hold a name, so one try more than the sweep left is enough.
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

    // The original is loaded in place only when its folder takes no file, because a loaded original blocks the build that replaces it.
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
        // dlclose unmaps only a library with no STB_GNU_UNIQUE symbol (GCC's -fno-gnu-unique), and a profiler may replace it. So nothing may keep a pointer into the library.
        ::dlclose(m_handle);
#endif
        m_handle = nullptr;
    }

    // After the unload, because Windows keeps a loaded copy locked.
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
