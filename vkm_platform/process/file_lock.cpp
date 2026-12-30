#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/file_lock.h"

#include <utility>

#if !defined(_WIN32)
    #include <cerrno>
    #include <cstring>
    #include <fcntl.h>
    #include <sys/file.h>
    #include <unistd.h>
#endif

#include "vkm_log/logger.h"

#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

#if defined(_WIN32)
namespace {

OVERLAPPED claimedByte() {
    // The last byte a signed 64-bit offset can name, past the end of any real file: a Windows lock is mandatory, so one on a byte in use would block reads and writes.
    OVERLAPPED byte = {};

    byte.Offset     = 0xFFFFFFFF;
    byte.OffsetHigh = 0x7FFFFFFF;
    return byte;
}

} // namespace
#endif

FileLock::FileLock(const std::filesystem::path& path)
    : FileLock(path, false)
{}

FileLock FileLock::wait(const std::filesystem::path& path) {
    return FileLock(path, true);
}

FileLock::FileLock(const std::filesystem::path& path, bool waits) {
#if defined(_WIN32)
    // Not inheritable, so a child process does not hold its parent's claim.
    const HANDLE file = ::CreateFileW(
        path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (file == INVALID_HANDLE_VALUE) {
        LOG_WARNING("Cannot open '%s' to claim it (error %lu)", path.string().c_str(), ::GetLastError());
        return;
    }
    OVERLAPPED byte = claimedByte();
    BOOL claimed    = ::LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &byte);
    if (!claimed && ::GetLastError() == ERROR_LOCK_VIOLATION && waits) {
        LOG_INFO("Waiting for '%s', which another claim holds", path.string().c_str());
        // The handle is synchronous, so the call returns once the lock is held.
        claimed = ::LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &byte);
    }
    if (!claimed) {
        const DWORD error = ::GetLastError();
        m_heldElsewhere = error == ERROR_LOCK_VIOLATION;
        if (!m_heldElsewhere) LOG_WARNING("Cannot claim '%s' (error %lu)", path.string().c_str(), error);
        ::CloseHandle(file);
        return;
    }
    m_handle = reinterpret_cast<intptr_t>(file);
#else
    // O_CLOEXEC keeps a child process from holding its parent's claim.
    const int file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (file < 0) {
        LOG_WARNING("Cannot open '%s' to claim it: %s", path.c_str(), std::strerror(errno));
        return;
    }
    int claimed = ::flock(file, LOCK_EX | LOCK_NB);
    if (claimed != 0 && errno == EWOULDBLOCK && waits) {
        LOG_INFO("Waiting for '%s', which another claim holds", path.c_str());
        do {
            claimed = ::flock(file, LOCK_EX);
        } while (claimed != 0 && errno == EINTR);
    }
    if (claimed != 0) {
        const int error = errno;
        m_heldElsewhere = error == EWOULDBLOCK;
        if (!m_heldElsewhere) LOG_WARNING("Cannot claim '%s': %s", path.c_str(), std::strerror(error));
        ::close(file);
        return;
    }
    m_handle = file;
#endif
}

FileLock::~FileLock() {
    release();
}

FileLock::FileLock(FileLock && other) noexcept
    : m_handle(std::exchange(other.m_handle, INVALID))
    , m_heldElsewhere(other.m_heldElsewhere)
{}

FileLock& FileLock::operator=(FileLock && other) noexcept {
    if (this != &other) {
        release();
        m_handle        = std::exchange(other.m_handle, INVALID);
        m_heldElsewhere = other.m_heldElsewhere;
    }
    return *this;
}

void FileLock::release() noexcept {
    if (m_handle == INVALID) return;
#if defined(_WIN32)
    const HANDLE file = reinterpret_cast<HANDLE>(m_handle);
    OVERLAPPED byte   = claimedByte();
    ::UnlockFileEx(file, 0, 1, 0, &byte);
    ::CloseHandle(file);
#else
    ::flock(static_cast<int>(m_handle), LOCK_UN);
    ::close(static_cast<int>(m_handle));
#endif
    m_handle = INVALID;
}

} // namespace Vkm::Platform
