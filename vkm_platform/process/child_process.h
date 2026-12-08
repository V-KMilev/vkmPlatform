#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Vkm::Platform {

namespace Detail {
/// A started program as its platform holds it: its process, its group or job, and its pipes' read ends.
struct Program;
}

/**
 * @brief A program run in the background: what it says as it runs read as it arrives, its answer kept whole for when it has exited.
 *
 * Standard error, where a program says what it does, and standard output, where a tool writes its answer, are two pipes, both read on a thread of its own, so neither waits on the other: a caller polls takeOutput() and running() from its frame, and reads answer() once the program has exited; standard input is empty. It inherits none of this process's handles but those three, and on Linux starts with no signal blocked and SIGTERM and SIGPIPE at their defaults; what else this process ignores, it ignores too, as a shell passes it on. The program runs in a group (Linux) or job (Windows) of its own, which stop() ends, as destroying it does. Should this process die without stopping it, on Windows the program and all it started are ended with its job; on Linux it alone is sent SIGTERM when the thread that started it ends, so start one from a thread that lives as long as it should.
 */
class ChildProcess {
    public:
        ChildProcess();
        ~ChildProcess();

        ChildProcess(const ChildProcess& other) = delete;
        ChildProcess& operator=(const ChildProcess& other) = delete;

        ChildProcess(ChildProcess && other) = delete;
        ChildProcess& operator=(ChildProcess && other) = delete;

    public:
        /**
         * @brief Start @p program with @p args in @p workingDir, ending any program started before.
         *
         * Each reaches the system as a C string, so one holding a NUL, which would cut it short, is refused.
         *
         * @param program    The executable, by path; a relative one, a bare name too, is found from this process's working folder, whatever @p workingDir is: nothing is searched for.
         * @param args       Its arguments, each passed as one argument. A batch file's (.bat, .cmd, whatever dots and spaces end its name) are read by cmd.exe too, so one holding a quote, a % or a line break is refused.
         * @param workingDir Where it runs; empty keeps this process's.
         * @return Whether it started; why not is in takeOutput().
         */
        [[nodiscard]] bool start(
            const std::filesystem::path& program,
            const std::vector<std::string>& args,
            const std::filesystem::path& workingDir = {}
        );

        /**
         * @brief Ask the program and all it started to stop, end what is left two seconds on, and wait.
         *
         * Asked is SIGTERM on Linux and, on Windows, the event of each that called listenForStop(); on Windows, with none of them asking, the job is ended at once. On Linux, what left the group, as a daemon's setsid does, is not reached.
         */
        void stop();

        /// What the program wrote to its standard error since the last call, as it wrote it, perhaps ending mid-line.
        std::string takeOutput();

        /// What the program wrote to its standard output, whole, once it has exited or been stopped; empty while it runs.
        std::string answer() const;

        /// Whether a program was started and has not yet exited.
        bool running() const;

        /**
         * @brief How the last program exited.
         *
         * @return Its exit code; -1 while it runs, when none started, or when it was stopped, and on Linux when a signal ended it. On Windows a crash reports its exception code.
         */
        int exitCode() const;

    private:
        /// Keep what the program writes until it exits, then its exit code.
        void readUntilExit();

    private:
        std::unique_ptr<Detail::Program> m_program;  ///< The started program, running or exited; none before start() or after stop().
        std::thread                      m_reader;

        mutable std::mutex m_mutex;   ///< Guards what the reader writes, below, while it runs.
        std::string        m_output;  ///< Its standard error, not yet taken.
        std::string        m_answer;  ///< Its standard output, all of it.
        int                m_exitCode = -1;
        bool               m_running  = false;
};

} // namespace Vkm::Platform
