#pragma once

#include <filesystem>
#include <string>

namespace Vkm::Platform {

/**
 * @brief Make any later crash of this process leave a report in @p folder: what crashed, where, and the stack.
 *
 * On Linux a crash is SIGSEGV, SIGBUS, SIGFPE, SIGILL or SIGABRT. On Windows it is an exception nothing handles, or abort(), and a minidump is written beside the report. The file is `crash-<UTC date>-<UTC time>-<process id>.txt`, and the minidump ends in `.dmp`. A report holds the top 64 frames of the stack, and says when the stack goes on below them. vkmLog's pending lines are written out first.
 *
 * Afterwards the crash goes to whatever handled it before, or ends the process as it would have. Another thread that crashes meanwhile waits while the report goes on.
 *
 * A stack overflow is reported only on the thread that called this and on the pool's workers.
 *
 * Call it once, when the program's log opens. A second call is the caller's error.
 *
 * @param folder Where reports go, created now if it is missing. If its path is so long that a report's name would not fit, no report is written, and the log says so.
 * @param about  The first lines of every report, such as the program's name, version and commit.
 */
void reportCrashes(const std::filesystem::path& folder, const std::string& about);

/**
 * @brief Tell the person who runs this program why it stops, in a place they will see.
 *
 * It is a line on standard error, but on Windows where standard error goes nowhere, as for a program started from the desktop, it is a message box, and the call returns when the person closes it.
 *
 * @param title   What failed: the title of the box, or the start of the line.
 * @param message Why it failed and what the person can do, such as where the log is.
 */
void showFailure(const std::string& title, const std::string& message);

} // namespace Vkm::Platform
