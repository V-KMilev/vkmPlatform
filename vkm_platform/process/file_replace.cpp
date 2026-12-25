#include "vkm_platform/process/file_replace.h"

#include <cstring>
#include <string>
#include <vector>

#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

#if defined(_WIN32)
namespace {

constexpr auto RENAME_WITH_FLAGS = static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);  ///< FileRenameInfoEx, of Windows 10, which the headers leave out of a build that also runs on older ones.

HANDLE openForDelete(const std::filesystem::path& path) {
    return ::CreateFileW(
        path.c_str(),
        DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
}

bool renameOverOpenFile(const std::filesystem::path& from, const std::filesystem::path& to) {
    const HANDLE file = openForDelete(from);
    if (file == INVALID_HANDLE_VALUE) return false;
    const std::wstring& name = to.native();
    const size_t bytes = name.size() * sizeof(wchar_t);
    std::vector<char> buffer(sizeof(FILE_RENAME_INFO) + bytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());

    info->Flags          = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(info->FileName, name.data(), bytes);
    const bool renamed = ::SetFileInformationByHandle(file, RENAME_WITH_FLAGS, info, static_cast<DWORD>(buffer.size())) != 0;
    ::CloseHandle(file);
    return renamed;
}

bool isHeld(const std::filesystem::path& path) {
    const HANDLE file = openForDelete(path);
    if (file == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_SHARING_VIOLATION;
    ::CloseHandle(file);
    // Whoever holds it lets it be deleted, or has closed it since the rename.
    return true;
}

std::error_code systemError(DWORD error) {
    return {static_cast<int>(error), std::system_category()};
}

std::error_code renameOver(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return {};
    const DWORD refused = ::GetLastError();
    // "Access denied" is the one answer for whatever is wrong with the target.
    if (refused != ERROR_ACCESS_DENIED) return systemError(refused);
    const DWORD attributes = ::GetFileAttributesW(to.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return systemError(refused);
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return std::make_error_code(std::errc::is_a_directory);
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0) return systemError(ERROR_FILE_READ_ONLY);
    if (renameOverOpenFile(from, to)) return {};
    return systemError(isHeld(to) ? ERROR_SHARING_VIOLATION : refused);
}

} // namespace
#endif

std::error_code replaceFile(
    const std::filesystem::path& from,
    const std::filesystem::path& to,
    [[maybe_unused]] std::chrono::milliseconds patience
) {
#if defined(_WIN32)
    using Clock = std::chrono::steady_clock;
    const Clock::time_point giveUp = Clock::now() + patience;
    std::error_code refused = renameOver(from, to);
    while (refused == systemError(ERROR_SHARING_VIOLATION) && Clock::now() < giveUp) {
        // Windows tells nobody when a file is closed, so this looks again after the shortest sleep there is.
        ::Sleep(1);
        refused = renameOver(from, to);
    }
    return refused;
#else
    std::error_code refused;
    std::filesystem::rename(from, to, refused);
    return refused;
#endif
}

} // namespace Vkm::Platform
