#pragma once

#include <chrono>
#include <filesystem>
#include <system_error>

namespace Vkm::Platform {

/**
 * @brief Rename a file over another in one step, so that whoever opens @p to finds the whole old file or the whole new one.
 *
 * Windows refuses this while another program has one of the two open, as a virus scanner or a backup has for a moment. It is then tried again until they are closed. Where the file system can do it, as NTFS can, an open @p to is replaced at once if everyone who has it open lets it be deleted. They go on reading the old file.
 *
 * @param from     The new file, on the same file system as @p to.
 * @param to       The name it gets. No file needs to be there.
 * @param patience How long it may wait for a file that is held open. Linux never waits.
 * @return No error once it is renamed. Else why not, and both files are as they were: on every system a folder in the way is std::errc::is_a_directory, and Windows also tells a read-only file (ERROR_FILE_READ_ONLY) from one that is still held (ERROR_SHARING_VIOLATION).
 */
std::error_code replaceFile(
    const std::filesystem::path& from,
    const std::filesystem::path& to,
    std::chrono::milliseconds patience
);

} // namespace Vkm::Platform
