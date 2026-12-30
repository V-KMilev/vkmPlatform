#pragma once

// How a program is started, for ChildProcess and TerminalProcess alike.

#include <array>
#include <chrono>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "vkm_platform/windows_api.h"

namespace Vkm::Platform::Detail {

/// A program that is to be started, and what it is given.
struct Command {
    std::filesystem::path                            program;      ///< Absolute once resolve() has passed it: it becomes argv[0], by which a program may find itself.
    std::vector<std::string>                         args;
    std::filesystem::path                            workingDir;   ///< Empty means this process's own.
    std::vector<std::pair<std::string, std::string>> environment;  ///< Variables that differ from this process's own. An empty value takes one out.
};

/// Make the program's path absolute, and return why the command cannot be started as it is, or nothing.
std::string resolve(Command& command);

/// What a person is told when @p command could not be started.
std::string refusal(const Command& command, const std::string& why);

/// What is left of @p most, which began to pass at @p begun.
std::chrono::milliseconds leftOf(std::chrono::milliseconds most, std::chrono::steady_clock::time_point begun);

#if defined(_WIN32)

/// What a program is given when it is created: the name, the value and the size that UpdateProcThreadAttribute takes.
struct Attribute {
    DWORD_PTR name;
    void*     value;
    SIZE_T    size;
};

/**
 * @brief Create the process of @p command.
 *
 * @param created   Takes its handles, which the caller closes.
 * @param given     Its standard input, output and errors. With nulls it takes them from its console, and never this process's own.
 * @param attribute PROC_THREAD_ATTRIBUTE_HANDLE_LIST with the handles that it inherits, or another. Without a list it inherits none.
 * @param flags     Creation flags beside those that this function needs.
 * @return Why it could not be created, or nothing once it is.
 */
std::string spawn(
    PROCESS_INFORMATION& created,
    const Command& command,
    const std::array<HANDLE, 3>& given,
    const Attribute& attribute,
    DWORD flags
);

/// The system's words for the last error of this thread.
std::string lastError();

void closeHandle(HANDLE& handle);

#else

/// A program that was started.
struct Started {
    int  pid    = 0;     ///< Also the id of its group, for as long as it is not reaped.
    int  exited = -1;    ///< A pidfd, which can be read once the program has exited.
    bool reaped = true;  ///< Whether nothing is left to wait for, as before the start.
};

/// What a program is the leader of.
enum class Leads {
    Group,    ///< A group of its own. It gets SIGTERM when the thread that started it ends.
    Session,  ///< A session of its own, with its input as the terminal of that session.
};

/**
 * @brief Start @p command, with no signal blocked or ignored.
 *
 * @param started Takes the program.
 * @param given   What it gets as its standard input, output and errors. It inherits no other descriptor.
 * @return Why it did not start, or nothing once it has.
 */
std::string spawn(Started& started, const Command& command, const std::array<int, 3>& given, Leads leads);

/// Whether the program has exited by the end of @p most, for which this waits.
bool exitsWithin(const Started& started, std::chrono::milliseconds most);

/// The exit code of a program that has exited: -1 when a signal ended it, or when it is reaped.
int exitCodeOf(const Started& started);

/// Wait for the program's end, unless that was done. Its id may then name another program.
void reap(Started& started);

void closeEnd(int& end);

#endif

} // namespace Vkm::Platform::Detail
