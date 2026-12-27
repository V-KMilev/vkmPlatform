#include "vkm_platform/process/file_remove.h"

#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

#if defined(_WIN32)
namespace {

constexpr auto DELETE_WITH_FLAGS = static_cast<FILE_INFO_BY_HANDLE_CLASS>(21);  ///< FileDispositionInfoEx, of Windows 10, which the headers leave out of a build that also runs on older ones.

bool removeAtOnce(const std::filesystem::path& path) {
    const HANDLE file = ::CreateFileW(
        path.c_str(),
        DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr
    );
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS;
    const bool removed = ::SetFileInformationByHandle(file, DELETE_WITH_FLAGS, &flags, sizeof(flags)) != 0;
    ::CloseHandle(file);
    return removed;
}

} // namespace
#endif

bool removeFile(const std::filesystem::path& path, std::error_code& ec) {
#if defined(_WIN32)
    if (removeAtOnce(path)) {
        ec.clear();
        return true;
    }
#endif
    // Also where the file system does not know the call above, and to say why nothing could be deleted.
    return std::filesystem::remove(path, ec);
}

} // namespace Vkm::Platform
