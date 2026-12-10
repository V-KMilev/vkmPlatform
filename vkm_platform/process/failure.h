#pragma once

#include <filesystem>
#include <string>

namespace Vkm::Platform {

/**
 * @brief From now on, a crash of this process leaves a report in @p folder: what crashed it, where, and its stack, a frame a line, each a module and the address in it its kept symbols read; vkmLog's lines are written out first.
 *
 * A crash is SIGSEGV, SIGBUS, SIGFPE, SIGILL or SIGABRT on Linux; on Windows an exception nothing handles, or abort(), with a minidump beside the report. The report is `crash-<UTC date>-<UTC time>-<process id>.txt` (and `.dmp`): kept where no heap is needed, it reads the stack's top 64 frames and holds 32 KiB of text, and says so where a stack or its text goes on past them. Then whatever handled the crash before has it, and with none the process ends as the crash would have ended it. A crash on another thread while the report is written waits for that end, so the report is whole, ten seconds at most: then it goes on as the first's does, as a report stuck on what that crash holds would hang it. A stack overflow is reported on the thread that called this and on the pool's workers alone: on another, too little is left to run the report on, and the process ends with none, or with one cut short. docs/how-it-works.md says how the stack is read. Called once, as the program's log opens; a second call is a caller's error.
 *
 * @param folder Where reports go, made now when missing: a program's log folder, so whoever has the log has the report. One whose path leaves a report's name no room in the longest path the system opens gets none, which the log says.
 * @param about  The report's first lines, as the program's name, its version and its commit, which the library does not know: its first 16 KiB, the rest cut, which the log says.
 */
void reportCrashes(const std::filesystem::path& folder, const std::string& about);

/**
 * @brief Tell the person running this program why it stops, where they will see it: a message box on Windows, where a windowed program has no terminal, returning once they close it; standard error on Linux.
 *
 * @param title   What failed, as the box's title, or the line's start.
 * @param message Why, and what they can do: where the log is.
 */
void showFailure(const std::string& title, const std::string& message);

} // namespace Vkm::Platform
