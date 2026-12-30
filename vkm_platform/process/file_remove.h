#pragma once

#include <filesystem>
#include <system_error>

namespace Vkm::Platform {

/**
 * @brief Delete a file as std::filesystem::remove() does, but free its name at once, even while somebody has the file open.
 *
 * It must be open in a way that lets it be deleted, as flushToDisk() opens it for a moment. The standard function then leaves the name on Windows until the file is closed, with some compilers and on some file systems. Whoever has the file open goes on reading it.
 *
 * @param path The file. An empty folder goes as well.
 * @param ec   Why it could not be deleted. No error when it was not there.
 * @return Whether there was a file, which is now gone.
 */
bool removeFile(const std::filesystem::path& path, std::error_code& ec);

} // namespace Vkm::Platform
