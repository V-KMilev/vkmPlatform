#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Vkm::Platform {

namespace Detail {
/// A terminal, and the program in it, as their platform holds them.
struct Terminal;
}

/// How many letters a terminal has room for, at least one each way.
struct TerminalSize {
    int columns = 80;
    int rows    = 24;
};

/**
 * @brief A program that runs in a terminal of its own, which this process shows and types into.
 *
 * It carries the bytes of a terminal, both ways: UTF-8 text with escape sequences. What they mean is for its user to know.
 *
 * Only start(), stop() and the destructor wait for the system or the program, so the rest can be called from a frame. Call it from one thread at a time. While nobody takes what the program writes, the system holds the program back.
 *
 * The program inherits no handle of this process but its terminal, and no signal that this process blocks or ignores.
 *
 * stop() closes the terminal, and so do destroying this object and the death of this process. The program and what runs in front in its terminal are told, as when a person closes a terminal's window. What was started to go on without a terminal, such as a browser, goes on.
 */
class TerminalProcess {
    public:
        static constexpr std::chrono::milliseconds DEFAULT_GRACE{2000};

    public:
        /**
         * @brief Make an object that has started nothing yet.
         *
         * @param grace How long the program may go on once its terminal is closed, before it is ended: in stop(), in a later start() and in the destructor.
         */
        explicit TerminalProcess(std::chrono::milliseconds grace = DEFAULT_GRACE);
        ~TerminalProcess();

        TerminalProcess(const TerminalProcess& other) = delete;
        TerminalProcess& operator=(const TerminalProcess& other) = delete;

        TerminalProcess(TerminalProcess && other) = delete;
        TerminalProcess& operator=(TerminalProcess && other) = delete;

    public:
        /**
         * @brief Start @p program in a new terminal, after stopping any program started before.
         *
         * On Windows it turns Ctrl+C on for this process too, because the program inherits whether it is on.
         *
         * @param program     The executable's path. No folder is searched for a bare name. ChildProcess::start() says more of it, of @p args and of @p workingDir.
         * @param size        The size that the terminal has from the start.
         * @param environment The variables that differ from this process's own; an empty value takes one out. On Linux a program reads in TERM what its terminal understands, so name that here.
         * @return Whether it started. If not, takeOutput() says why. On a Linux older than 5.3 and on a Windows older than 10 1809 nothing starts.
         */
        [[nodiscard]] bool start(
            const std::filesystem::path& program,
            const std::vector<std::string>& args,
            const std::filesystem::path& workingDir,
            TerminalSize size,
            const std::vector<std::pair<std::string, std::string>>& environment = {}
        );

        /// Type @p bytes into the terminal; what it has no room for goes out in later calls of takeOutput().
        void write(std::string_view bytes);

        /**
         * @brief Take the next bytes that the program wrote, which may end in the middle of a letter.
         *
         * Call it in every frame until it gives none, or until the frame has no more time for it, as a program can write without an end. It also sends what is still to be typed, and finds out that the program has ended.
         */
        std::string takeOutput();

        /// Give the terminal another size and tell the program.
        void resize(TerminalSize size);

        /// Close the terminal, wait for the program's end, and end it when the grace is over.
        void stop();

        /**
         * @brief How the last program exited.
         *
         * @return Its exit code. -1 while it runs, when none was started, when stop() ended it and, on Linux, when a signal did. On Windows a crash gives its exception code.
         */
        int exitCode() const { return m_exitCode; }

        /// Whether a program was started that takeOutput() has not seen the end of. Everything that it wrote is given before that.
        bool running() const { return m_terminal != nullptr; }

        /// How many bytes write() was given that the terminal had no room for yet. It grows without an end when a program never reads what it is sent.
        size_t unsent() const { return m_typed.size(); }

    private:
        std::chrono::milliseconds         m_grace;
        std::unique_ptr<Detail::Terminal> m_terminal;  ///< Null while no program runs.
        std::string                       m_typed;     ///< What write() was given and the terminal had no room for.
        std::string                       m_refusal;   ///< Why the last program did not start, for takeOutput().
        int                               m_exitCode = -1;
};

} // namespace Vkm::Platform
