#pragma once

#include <filesystem>

namespace Vkm::Platform {

/**
 * @brief The folder the running executable is in.
 *
 * @return Its absolute path, or empty, logged, when the system does not say: on Linux, past a page's length.
 */
std::filesystem::path executableDir();

/**
 * @brief Where the system keeps a user's configuration: `%APPDATA%` on Windows; `$XDG_CONFIG_HOME` when it is absolute, else `~/.config`, on Linux.
 *
 * Read from the environment on each call; nothing is created.
 *
 * @return The folder, or empty when the environment names none.
 */
std::filesystem::path userConfigDir();

/**
 * @brief Where the system keeps a user's state, apart from their configuration: `%LOCALAPPDATA%` on Windows; `$XDG_STATE_HOME` when it is absolute, else `~/.local/state`, on Linux.
 *
 * Read from the environment on each call; nothing is created.
 *
 * @return The folder, or empty when the environment names none.
 */
std::filesystem::path userStateDir();

/**
 * @brief Where a person keeps their own files, which a program offers to put the ones it makes for them in: Windows' Documents, wherever its owner moved it; on Linux the home folder.
 *
 * Asked of the system on each call; nothing is created.
 *
 * @return The folder, or empty when the system names none.
 */
std::filesystem::path userDocumentsDir();

/**
 * @brief Write what this process prints to the console it was started from, if it opened none of its own: a Windows GUI executable opens no terminal, so started from one it would print nowhere.
 *
 * A process with a console already is left as it is, and so is a stream its starter sent to a file or a pipe. Nothing on Linux, where a process prints where it was started.
 */
void attachParentConsole();

/**
 * @brief Hear the system ask this process to stop, from now on: SIGINT (Ctrl+C) or SIGTERM; on Windows Ctrl+C, Ctrl+Break, its console closing, or ChildProcess::stop.
 *
 * From then on none of these ends the process but a Windows console closing, which the system ends a few seconds on: it is the caller's to ask stopRequested() each frame and leave through its normal exit. Called first in main, so a stop asked while the program starts is heard; a process that never calls it keeps the system's default, which ends it. A second call does nothing. On Windows a stop event that will not open is logged.
 */
void listenForStop();

/// Whether the system has asked this process to stop since listenForStop(); false before it.
bool stopRequested();

} // namespace Vkm::Platform
