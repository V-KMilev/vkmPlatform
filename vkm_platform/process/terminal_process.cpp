#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/terminal_process.h"

#if defined(_WIN32)
    #include <algorithm>
    #include <future>
    #include <system_error>
#else
    #include <cerrno>
    #include <csignal>
    #include <cstdlib>
    #include <cstring>
    #include <fcntl.h>
    #include <sys/ioctl.h>
    #include <termios.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"

#include "vkm_platform/detail/program_start.h"

namespace Vkm::Platform {

#if defined(_WIN32)

struct Detail::Terminal {
    HANDLE            process = nullptr;
    HPCON             console = nullptr;  ///< Null once it is being closed.
    HANDLE            screen  = nullptr;  ///< This process's end of what the console draws. It never waits, and neither does the next.
    HANDLE            keys    = nullptr;  ///< This process's end of what is typed.
    std::future<void> closed;             ///< Set once the console has ended, which Windows before 11 24H2 waits for when it is asked to close one.
};

#else

struct Detail::Terminal {
    Started started;
    int     screen = -1;  ///< This process's end of the terminal, which never waits.
};

#endif

namespace {

using Detail::Terminal;

// Each platform defines these. open() returns why the program did not start, or nothing once it has. send() returns how many of the bytes the terminal had room for. read() returns false once the program has ended and all that it wrote is read. hangUp() closes the terminal, and endsWithin() returns whether the program has ended since.

std::string open(Terminal& opened, const Detail::Command& command, TerminalSize size);
size_t send(Terminal& terminal, std::string_view bytes);
bool read(Terminal& terminal, std::string& bytes);
void setSize(Terminal& terminal, TerminalSize size);
void hangUp(Terminal& terminal);
bool endsWithin(Terminal& terminal, std::chrono::milliseconds grace);
void end(Terminal& terminal);
int exitOf(Terminal& terminal);
void release(Terminal& terminal);

bool hasRoom(TerminalSize size) {
    return VKM_GUARD(size.columns > 0 && size.rows > 0, "a terminal of %d columns and %d rows", size.columns, size.rows);
}

} // namespace

TerminalProcess::TerminalProcess(std::chrono::milliseconds grace) : m_grace(grace) {}

TerminalProcess::~TerminalProcess() {
    stop();
}

bool TerminalProcess::start(
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir,
    TerminalSize size,
    const std::vector<std::pair<std::string, std::string>>& environment
) {
    if (!hasRoom(size)) return false;
    stop();
    m_exitCode = -1;

    Detail::Command command{program, args, workingDir, environment};
    auto opened     = std::make_unique<Terminal>();
    std::string why = Detail::resolve(command);
    if (why.empty()) why = open(*opened, command, size);
    m_refusal = why.empty() ? "" : Detail::refusal(command, why);
    if (why.empty()) m_terminal = std::move(opened);
    return running();
}

void TerminalProcess::write(std::string_view bytes) {
    if (!m_terminal || bytes.empty()) return;
    m_typed += bytes;
    m_typed.erase(0, send(*m_terminal, m_typed));
}

std::string TerminalProcess::takeOutput() {
    std::string bytes;
    if (!m_terminal) {
        bytes.swap(m_refusal);
        return bytes;
    }
    if (!m_typed.empty()) m_typed.erase(0, send(*m_terminal, m_typed));
    if (read(*m_terminal, bytes)) return bytes;
    m_exitCode = exitOf(*m_terminal);
    release(*m_terminal);
    m_terminal.reset();
    m_typed.clear();
    return bytes;
}

void TerminalProcess::resize(TerminalSize size) {
    if (hasRoom(size) && m_terminal) setSize(*m_terminal, size);
}

void TerminalProcess::stop() {
    m_refusal.clear();
    if (!m_terminal) return;
    hangUp(*m_terminal);
    if (!endsWithin(*m_terminal, m_grace)) end(*m_terminal);
    release(*m_terminal);
    m_terminal.reset();
    m_typed.clear();
}

#if defined(_WIN32)

namespace {

constexpr DWORD PIPE_BYTES = 64 * 1024;  ///< What each pipe is asked to hold.

// Windows has the calls of a pseudo console since 10 1809. They are looked up, because a program that links them does not start at all on an older one.
template<typename Call>
Call* consoleCall(const char* name) {
    return reinterpret_cast<Call*>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name)));
}

COORD coordOf(TerminalSize size) {
    return {static_cast<SHORT>(size.columns), static_cast<SHORT>(size.rows)};
}

// Before Windows 11 24H2 the call returns only once the console has ended. The console first draws what is left, for which somebody has to read.
void close(Terminal& terminal) {
    if (!terminal.console) return;
    terminal.closed  = std::async(std::launch::async, consoleCall<decltype(ClosePseudoConsole)>("ClosePseudoConsole"), terminal.console);
    terminal.console = nullptr;
}

std::string open(Terminal& opened, const Detail::Command& command, TerminalSize size) {
    const auto createConsole = consoleCall<decltype(CreatePseudoConsole)>("CreatePseudoConsole");
    if (!createConsole) return "a terminal takes Windows 10 1809 or later";

    HANDLE typed    = nullptr;
    HANDLE drawn    = nullptr;
    DWORD never     = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    const bool made = CreatePipe(&typed, &opened.keys, nullptr, PIPE_BYTES)
        && CreatePipe(&opened.screen, &drawn, nullptr, PIPE_BYTES)
        && SetNamedPipeHandleState(opened.keys, &never, nullptr, nullptr)
        && SetNamedPipeHandleState(opened.screen, &never, nullptr, nullptr);
    const HRESULT result = made ? createConsole(coordOf(size), typed, drawn, 0, &opened.console) : HRESULT_FROM_WIN32(GetLastError());
    // The console has its own copies of these.
    Detail::closeHandle(typed);
    Detail::closeHandle(drawn);
    std::string why = SUCCEEDED(result) ? "" : "no terminal for it: " + std::system_category().message(result);

    // A process that was started with Ctrl+C turned off hands that on, and Ctrl+C would then end nothing in the terminal.
    SetConsoleCtrlHandler(nullptr, FALSE);
    PROCESS_INFORMATION info{};
    const Detail::Attribute inside = {PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, opened.console, sizeof(opened.console)};
    if (why.empty()) why = Detail::spawn(info, command, {}, inside, 0);
    Detail::closeHandle(info.hThread);
    opened.process = info.hProcess;
    if (!why.empty()) {
        hangUp(opened);
        release(opened);
    }
    return why;
}

size_t send(Terminal& terminal, std::string_view bytes) {
    // A pipe that never waits may take such a write whole or not at all, so a long paste goes in pieces.
    constexpr size_t PIECE = 4096;
    size_t sent = 0;
    while (sent < bytes.size()) {
        const std::string_view piece = bytes.substr(sent, PIECE);
        DWORD took = 0;
        WriteFile(terminal.keys, piece.data(), static_cast<DWORD>(piece.size()), &took, nullptr);
        sent += took;
        if (took < piece.size()) break;
    }
    return sent;
}

bool read(Terminal& terminal, std::string& bytes) {
    // The console still draws what the program wrote last, and it ends only when it is closed.
    const bool exited = endsWithin(terminal, std::chrono::milliseconds(0));
    if (exited) close(terminal);

    char  buffer[4096];
    DWORD got = 0;
    const bool open = ReadFile(terminal.screen, buffer, sizeof(buffer), &got, nullptr) || GetLastError() == ERROR_NO_DATA;
    bytes.append(buffer, got);
    return open || !exited;
}

void setSize(Terminal& terminal, TerminalSize size) {
    if (terminal.console) consoleCall<decltype(ResizePseudoConsole)>("ResizePseudoConsole")(terminal.console, coordOf(size));
}

void hangUp(Terminal& terminal) {
    close(terminal);
    if (!terminal.closed.valid()) return;
    // Before Windows 11 24H2 a console may never end once its reader has gone, so what it still draws is read and dropped until it has.
    terminal.closed = std::async(std::launch::async, [&terminal, console = std::move(terminal.closed)] {
        char  dropped[PIPE_BYTES];
        DWORD got = 0;
        while (console.wait_for(std::chrono::milliseconds(1)) != std::future_status::ready) ReadFile(terminal.screen, dropped, sizeof(dropped), &got, nullptr);
        Detail::closeHandle(terminal.screen);
    });
}

bool endsWithin(Terminal& terminal, std::chrono::milliseconds grace) {
    const auto most = std::clamp<std::chrono::milliseconds::rep>(grace.count(), 0, INFINITE - 1);
    return WaitForSingleObject(terminal.process, static_cast<DWORD>(most)) == WAIT_OBJECT_0;
}

void end(Terminal& terminal) {
    TerminateProcess(terminal.process, 1);
}

int exitOf(Terminal& terminal) {
    DWORD code = 0;
    return GetExitCodeProcess(terminal.process, &code) ? static_cast<int>(code) : -1;
}

void release(Terminal& terminal) {
    if (terminal.closed.valid()) terminal.closed.wait();
    Detail::closeHandle(terminal.screen);
    Detail::closeHandle(terminal.keys);
    Detail::closeHandle(terminal.process);
}

} // namespace

#else

namespace {

std::string open(Terminal& opened, const Detail::Command& command, TerminalSize size) {
    opened.screen = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
    const bool made = opened.screen >= 0 && unlockpt(opened.screen) == 0;
    // The program's end, from this one and not by its name, which names another terminal where /dev/pts is not this process's.
    int theirs = made ? ioctl(opened.screen, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC) : -1;
    termios modes{};
    std::string why;
    if (theirs >= 0 && tcgetattr(theirs, &modes) == 0) {
        // With IUTF8, Backspace takes a whole letter out of a line that the system edits. Without IXON, Ctrl+S is a key like any other, where the terminal would stand still at it.
        modes.c_iflag = (modes.c_iflag | IUTF8) & ~static_cast<tcflag_t>(IXON);
        tcsetattr(theirs, TCSANOW, &modes);
        setSize(opened, size);
        why = Detail::spawn(opened.started, command, {theirs, theirs, theirs}, Detail::Leads::Session);
    } else {
        why = std::string("no terminal for it: ") + std::strerror(errno);
    }
    Detail::closeEnd(theirs);
    if (!why.empty()) release(opened);
    return why;
}

size_t send(Terminal& terminal, std::string_view bytes) {
    const ssize_t took = ::write(terminal.screen, bytes.data(), bytes.size());
    return took > 0 ? static_cast<size_t>(took) : 0;
}

bool read(Terminal& terminal, std::string& bytes) {
    // The look comes before the read, so that the last words of a program that has exited are there. What it left running may write on forever, so after the exit no more is taken than a terminal could hold.
    constexpr size_t MOST_HELD = 64 * 1024;
    const bool exited = endsWithin(terminal, std::chrono::milliseconds(0));
    char    buffer[4096];
    ssize_t got = 0;
    do {
        got = ::read(terminal.screen, buffer, sizeof(buffer));
        if (got > 0) bytes.append(buffer, static_cast<size_t>(got));
    } while ((got > 0 && exited && bytes.size() < MOST_HELD) || (got < 0 && errno == EINTR));
    return !exited;
}

void setSize(Terminal& terminal, TerminalSize size) {
    winsize letters{};
    letters.ws_col = static_cast<unsigned short>(size.columns);
    letters.ws_row = static_cast<unsigned short>(size.rows);
    ioctl(terminal.screen, TIOCSWINSZ, &letters);
}

void hangUp(Terminal& terminal) {
    Detail::closeEnd(terminal.screen);
}

bool endsWithin(Terminal& terminal, std::chrono::milliseconds grace) {
    return Detail::exitsWithin(terminal.started, grace);
}

void end(Terminal& terminal) {
    kill(-terminal.started.pid, SIGKILL);
}

int exitOf(Terminal& terminal) {
    return Detail::exitCodeOf(terminal.started);
}

void release(Terminal& terminal) {
    Detail::closeEnd(terminal.screen);
    Detail::reap(terminal.started);
    Detail::closeEnd(terminal.started.exited);
}

} // namespace

#endif

} // namespace Vkm::Platform
