#pragma once

#include <filesystem>

namespace Vkm::Platform {

/**
 * @brief The folder that holds the running executable.
 *
 * @return Its absolute path, or an empty one, which is logged, when the system does not give it. On Linux that happens to a path longer than a page.
 */
std::filesystem::path executableDir();

/**
 * @brief The folder where the system keeps a user's configuration.
 *
 * On Windows it is `%APPDATA%`. On Linux it is `$XDG_CONFIG_HOME` when that is absolute, else `~/.config`. Nothing is created.
 *
 * @return Empty when the environment names none.
 */
std::filesystem::path userConfigDir();

/**
 * @brief The folder where the system keeps a user's state, apart from their configuration.
 *
 * On Windows it is `%LOCALAPPDATA%`. On Linux it is `$XDG_STATE_HOME` when that is absolute, else `~/.local/state`. Nothing is created.
 *
 * @return Empty when the environment names none.
 */
std::filesystem::path userStateDir();

/**
 * @brief The folder where a person keeps their own files.
 *
 * On Windows it is Documents, wherever its owner moved it. On Linux it is the home folder. Nothing is created.
 *
 * @return Empty when the system names none.
 */
std::filesystem::path userDocumentsDir();

/**
 * @brief Send what this process prints to the console it was started from, if it has none of its own.
 *
 * A Windows GUI executable prints nowhere without this, even when started from a terminal. A stream its starter sent to a file or a pipe is left as it is. On Linux this does nothing.
 */
void attachParentConsole();

/**
 * @brief From now on, note when the system asks this process to stop, instead of letting that end it.
 *
 * On Linux the request is SIGINT (Ctrl+C), SIGTERM, or SIGHUP, which a closing terminal sends; a program that nohup started goes on ignoring that one. On Windows it is Ctrl+C, Ctrl+Break, the console closing, or ChildProcess::stop. Check stopRequested() each frame and leave through the normal exit. Only a closing Windows console still ends the process by itself, after a few seconds.
 *
 * Call it first in main, so that a request that comes while the program starts is noticed too. A second call does nothing. On Windows a stop event that cannot be opened is logged, and ChildProcess::stop then ends this process without asking.
 */
void listenForStop();

/// Whether the system has asked this process to stop since listenForStop() was called.
bool stopRequested();

} // namespace Vkm::Platform
