#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Vkm::Platform {

namespace Detail {
/// A started program as its platform holds it.
struct Program;
}

/**
 * @brief A program that runs in the background while this process reads what it writes.
 *
 * Both its outputs are read on a thread of this object's own, so a program that fills one never blocks on the other. Standard error is what it says while it runs: poll takeOutput() and running() each frame. Standard output is a tool's answer: read answer() once the program has exited. Its standard input is empty.
 *
 * A program that this process talks with is started by converse() instead: write() gives it input, and takeAnswer() what it answered so far.
 *
 * Call it from one thread at a time. Only takeOutput(), takeAnswer() and running() may also be called while another thread is in stop(), which can take as long as the grace.
 *
 * It inherits no handle of this process but those three. On Linux it starts with no signal blocked, and with SIGTERM and SIGPIPE at their defaults; any other signal this process ignores, it ignores too.
 *
 * stop() ends the program and everything it started, and so does destroying this object. If this process dies without stopping it, Windows ends all of them. Linux sends SIGTERM to the program alone, when the thread that started it ends, so start it from a thread that lives as long as the program should.
 */
class ChildProcess {
    public:
        static constexpr std::chrono::milliseconds DEFAULT_GRACE{2000};

    public:
        /**
         * @brief Make an object that has started nothing yet.
         *
         * @param grace How long a program that was asked to stop may take before it is ended: in stop(), in a later start() and in the destructor, each of which waits that long at most. With 0 or less it is asked and then ended at once.
         */
        explicit ChildProcess(std::chrono::milliseconds grace = DEFAULT_GRACE);
        ~ChildProcess();

        ChildProcess(const ChildProcess& other) = delete;
        ChildProcess& operator=(const ChildProcess& other) = delete;

        ChildProcess(ChildProcess && other) = delete;
        ChildProcess& operator=(ChildProcess && other) = delete;

    public:
        /**
         * @brief Start @p program with @p args in @p workingDir, after stopping any program started before.
         *
         * One of the three that holds a NUL is refused.
         *
         * @param program    The executable's path. A relative path, even a bare name, starts at this process's working folder and not at @p workingDir; no folder is searched for it.
         * @param args       Each is passed as one argument. For a batch file (a name ending in .bat or .cmd, whatever dots and spaces follow), one that holds a quote, a % or a line break is refused, because cmd.exe would act on it.
         * @param workingDir The folder it runs in; empty means this process's own.
         * @return Whether it started. If not, takeOutput() says why. On a Linux older than 5.3 nothing starts.
         */
        [[nodiscard]] bool start(
            const std::filesystem::path& program,
            const std::vector<std::string>& args,
            const std::filesystem::path& workingDir = {}
        );

        /**
         * @brief Start @p program as start() does, with an input that write() fills.
         *
         * Its input ends when it is stopped.
         */
        [[nodiscard]] bool converse(
            const std::filesystem::path& program,
            const std::vector<std::string>& args,
            const std::filesystem::path& workingDir = {}
        );

        /**
         * @brief Write @p bytes to the input of a program that converse() started.
         *
         * It returns at once while the program reads its input: the system holds some 64 KB for it.
         *
         * @return Whether all of it was written. False once the program has closed its input or exited, and when it read too little for as long as the grace; its input then ends, because it holds a part of @p bytes.
         */
        [[nodiscard]] bool write(std::string_view bytes);

        /**
         * @brief Ask the program and everything it started to stop, end what is left after the grace, and wait for it.
         *
         * Asking is SIGTERM to the group on Linux, which does not reach a process that left the group, as a daemon does. On Windows it sets the stop event of each process that called listenForStop(); if none did, they are ended at once.
         */
        void stop();

        /// What the program wrote to its standard error since the last call, which may end in the middle of a line.
        std::string takeOutput();

        /// Everything the program wrote to its standard output, but for what takeAnswer() gave, once it has exited or been stopped; empty while it runs.
        std::string answer() const;

        /// What the program wrote to its standard output since the last call, which may end in the middle of a line.
        std::string takeAnswer();

        /// Whether a program was started and has not yet exited.
        bool running() const;

        /**
         * @brief How the last program exited.
         *
         * @return Its exit code. -1 while the program runs, when none was started, when stop() ended it and, on Linux, when a signal did. On Windows a crash gives its exception code.
         */
        int exitCode() const;

    private:
        /// What start() and converse() do. Without @p talks, the program's input is empty.
        bool begin(
            const std::filesystem::path& program,
            const std::vector<std::string>& args,
            const std::filesystem::path& workingDir,
            bool talks
        );

        /// Keep what the program writes until it exits, then keep its exit code.
        void readUntilExit();

    private:
        std::chrono::milliseconds        m_grace;
        std::unique_ptr<Detail::Program> m_program;  ///< Null before start() and after stop().
        std::thread                      m_reader;

        mutable std::mutex m_mutex;   ///< Guards the members below, which the reader writes while it runs.
        std::string        m_output;  ///< The part of its standard error that takeOutput() has not taken yet.
        std::string        m_answer;  ///< The part of its standard output that takeAnswer() has not taken yet.
        int                m_exitCode = -1;
        bool               m_running  = false;
};

} // namespace Vkm::Platform
