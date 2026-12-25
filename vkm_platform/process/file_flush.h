#pragma once

#include <filesystem>

namespace Vkm::Platform {

/**
 * @brief Wait until the disk holds what was written to a file, so that a power cut leaves it there.
 *
 * Until then the system may have it in memory alone. This holds for the file's data: a name that is new, or was changed by a rename, may still be in memory. The wait can be far longer than a frame, so it is not for a thread that draws them.
 *
 * @param path The file. The stream that wrote it may still be open, but must be flushed, because this cannot reach the stream's own buffer.
 * @return False when there is no such file. False too, after logging why, when it cannot be opened or the system could not write it. A file system that has no such flush counts as done.
 */
bool flushToDisk(const std::filesystem::path& path);

} // namespace Vkm::Platform
