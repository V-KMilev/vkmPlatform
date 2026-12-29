#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/file_flush.h"

#if !defined(_WIN32)
    #include <cerrno>
    #include <cstring>
    #include <fcntl.h>
    #include <unistd.h>
#endif

#include "vkm_log/logger.h"

#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

bool flushToDisk(const std::filesystem::path& path) {
#if defined(_WIN32)
    const HANDLE file = ::CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    DWORD error = file == INVALID_HANDLE_VALUE ? ::GetLastError() : ERROR_SUCCESS;
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
    if (error != ERROR_SUCCESS) {
        LOG_WARNING("Cannot open '%s' to flush it (error %lu)", path.string().c_str(), error);
        return false;
    }
    if (!::FlushFileBuffers(file)) error = ::GetLastError();
    ::CloseHandle(file);
    // The last two are the answers of a file system that has no such flush.
    if (error == ERROR_SUCCESS || error == ERROR_INVALID_FUNCTION || error == ERROR_NOT_SUPPORTED) return true;
    LOG_WARNING("Cannot flush '%s' to the disk (error %lu)", path.string().c_str(), error);
    return false;
#else
    const int file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0 && errno == ENOENT) return false;
    if (file < 0) {
        LOG_WARNING("Cannot open '%s' to flush it: %s", path.c_str(), std::strerror(errno));
        return false;
    }
    int error = 0;
    do {
        error = ::fsync(file) == 0 ? 0 : errno;
    } while (error == EINTR);
    ::close(file);
    // EINVAL is the answer of a file system that has no such flush.
    if (error == 0 || error == EINVAL) return true;
    LOG_WARNING("Cannot flush '%s' to the disk: %s", path.c_str(), std::strerror(error));
    return false;
#endif
}

} // namespace Vkm::Platform
