#include "vkm_platform/process/child_process.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <functional>
#include <optional>
#include <string_view>
#include <system_error>

#if !defined(_WIN32)
    #include <cerrno>
    #include <csignal>
    #include <cstring>
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/ioctl.h>
    #include <sys/prctl.h>
    #include <sys/resource.h>
    #include <sys/syscall.h>
    #include <sys/wait.h>
    #include <unistd.h>

    #if __has_include(<linux/close_range.h>)
        #include <linux/close_range.h>
    #endif
#endif

#include "vkm_platform/detail/stop_event.h"
#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

namespace {

enum class Pipe {
    Errors,  ///< Standard error: what it says as it runs.
    Answer,  ///< Standard output: what a tool answers.
    Count
};

constexpr size_t PIPES = static_cast<size_t>(Pipe::Count);

} // namespace

#if defined(_WIN32)

struct Detail::Program {
    HANDLE                    process = nullptr;
    HANDLE                    job     = nullptr;  ///< Holds the program and all it starts.
    std::array<HANDLE, PIPES> pipes   = {};       ///< The read ends, by Pipe; null once one has ended.
};

#else

static_assert(PIPES == 2, "a Program's pipes start at -1, one each");

struct Detail::Program {
    pid_t                  pid    = 0;         ///< Its group's id too, while it is unreaped.
    std::array<int, PIPES> pipes  = {-1, -1};  ///< The read ends, by Pipe; -1 once one has ended.
    bool                   reaped = false;     ///< Reaped by stop(), or by start() when no thread reads it, never by the reader: its id stays its group's until then.
};

#endif

namespace {

using Detail::Program;

using Keep = std::function<void(Pipe pipe, std::string_view bytes)>;

constexpr int ASK_MS = 50;  ///< How long the reader waits on quiet pipes before it asks after the program.

constexpr size_t READ_BYTES = 4096;  ///< The most one read of a pipe takes.

constexpr auto STOP_GRACE = std::chrono::seconds(2);  ///< How long what stop() asks has to leave.

constexpr auto STOP_POLL = std::chrono::milliseconds(20);  ///< How often stop() looks whether what it asked has left.

// What the policy below asks of each platform, defined per platform after it. spawn() says why the program did not start, nothing once it has; ask() whether any of it was asked, else stop() ends it at once; readWithin() whether a pipe is still open; exitOf() nothing while the program runs.

std::string spawn(
    Program& started,
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir
);
bool ask(Program& program);
bool runs(Program& program);
void end(Program& program);
bool readWithin(Program& program, const Keep& keep, int waitMs);
void readHeld(Program& program, const Keep& keep);
std::optional<int> exitOf(Program& program, bool wait);
void release(Program& program);

template<typename Text>
bool holdsNul(const Text& text) {
    return text.find(typename Text::value_type()) != Text::npos;
}

} // namespace

ChildProcess::ChildProcess() = default;

ChildProcess::~ChildProcess() {
    stop();
}

bool ChildProcess::start(
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir
) {
    // Once stopped, no reader runs until the one made below: what it shares is this thread's until then.
    stop();
    m_output.clear();
    m_answer.clear();
    m_exitCode = -1;

    // A relative program, a bare name too, is found from this process's working folder, whatever workingDir is, and passed as found: a program finds itself by its own argv[0], and nothing is searched for.
    std::error_code unresolved;
    const std::filesystem::path absolute = std::filesystem::absolute(program, unresolved);
    const std::filesystem::path found    = unresolved ? program : absolute;

    // The program, its folder and each argument reach the system as C strings, which a NUL would end there.
    const bool cut = holdsNul(program.native()) || holdsNul(workingDir.native())
        || std::any_of(args.begin(), args.end(), holdsNul<std::string>);
    auto started    = std::make_unique<Program>();
    std::string why = cut
        ? "the program, its folder or an argument holds a NUL, which would cut it short"
        : spawn(*started, found, args, workingDir);
    if (why.empty()) {
        m_program = std::move(started);
        m_running = true;
        try {
            m_reader = std::thread(&ChildProcess::readUntilExit, this);
            return true;
        } catch (const std::exception& error) {
            // Ended now: with nothing to read it, its pipes would fill and its exit go unheard.
            end(*m_program);
            release(*m_program);
            m_program.reset();
            m_running = false;
            why       = std::string("no thread to read it: ") + error.what();
        }
    }
    const std::string in = workingDir.empty() ? std::string() : " in " + workingDir.string();
    m_output = "could not start " + found.string() + in + ": " + why + "\n";
    return false;
}

void ChildProcess::stop() {
    if (!m_program) return;
    Program& program  = *m_program;
    const bool ending = running();

    // Asked first, though the program may have exited, as what it started may not have; what is left of the group two seconds on is ended.
    if (ask(program)) {
        const auto deadline = std::chrono::steady_clock::now() + STOP_GRACE;
        while (runs(program) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(STOP_POLL);
        }
    }
    if (runs(program)) end(program);

    m_reader.join();
    release(program);
    m_program.reset();
    if (ending) m_exitCode = -1;
}

std::string ChildProcess::takeOutput() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string out;
    out.swap(m_output);
    return out;
}

std::string ChildProcess::answer() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_running ? std::string() : m_answer;
}

bool ChildProcess::running() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_running;
}

int ChildProcess::exitCode() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_exitCode;
}

void ChildProcess::readUntilExit() {
    // A pipe ends when every holder closes it, which a daemon the program left behind never does: so the program is asked after each read and each quiet wait, and once it has exited, what the pipes hold then is the last of what it wrote.
    Program& program = *m_program;
    const Keep keep = [this](Pipe pipe, std::string_view bytes) {
        std::lock_guard<std::mutex> lock(m_mutex);
        (pipe == Pipe::Answer ? m_answer : m_output).append(bytes);
    };

    std::optional<int> code;
    while (readWithin(program, keep, ASK_MS)) {
        code = exitOf(program, false);
        if (code) break;
    }
    if (code) readHeld(program, keep);
    if (!code) code = exitOf(program, true);

    std::lock_guard<std::mutex> lock(m_mutex);
    m_exitCode = *code;
    m_running  = false;
}

#if defined(_WIN32)

namespace {

constexpr DWORD PIPE_BYTES = 1 << 20;  ///< How far a writer may run ahead of a reader waiting out ASK_MS.

constexpr size_t FIRST_IDS = 16;  ///< The process ids processesIn makes room for at first, before the job says how many it holds.

std::wstring quoted(const std::wstring& arg) {
    // Quoted as CommandLineToArgvW reads an argument back.
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t slashes   = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        // Backslashes before a quote are doubled, and the quote escaped.
        out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, L'\\');
    return out + L"\"";
}

std::wstring commandLine(
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    std::string& why
) {
    // A batch file runs through cmd.exe, which reads the line again and acts on more than a space outside quotes: there every word is quoted as cmd.exe reads quotes, with no escapes, and one holding what quotes leave to cmd.exe is refused. /s strips the outer quotes and runs the rest as written; /v:off keeps a ! as written.
    // As the system reads a name: without the dots and spaces that end it, then by its last four characters, so x.bat. and .bat are batch files too.
    std::wstring name = program.filename().wstring();
    while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
    const wchar_t* last  = name.c_str() + (name.size() < 4 ? 0 : name.size() - 4);
    const bool     batch = _wcsicmp(last, L".cmd") == 0 || _wcsicmp(last, L".bat") == 0;
    std::vector<std::wstring> words = {program.wstring()};
    for (const std::string& arg : args) words.push_back(std::filesystem::path(arg).wstring());

    std::wstring command;
    for (const std::wstring& word : words) {
        if (batch && word.find_first_of(L"\"%\r\n") != std::wstring::npos) {
            why = "cmd.exe, which runs it, would act on the quote, % or line break in "
                + std::filesystem::path(word).string();
            return {};
        }
        command += (command.empty() ? L"" : L" ") + (batch ? L"\"" + word + L"\"" : quoted(word));
    }
    if (!batch) return command;

    // With no ComSpec, the system's own cmd.exe: a bare name is searched for in the program's and the working folder first. Each read into the room the system says it takes.
    std::wstring shell(GetEnvironmentVariableW(L"ComSpec", nullptr, 0), L'\0');
    const DWORD  length = GetEnvironmentVariableW(L"ComSpec", shell.data(), static_cast<DWORD>(shell.size()));
    shell.resize(length < shell.size() ? length : 0);
    if (shell.empty()) {
        std::wstring system(GetSystemDirectoryW(nullptr, 0), L'\0');
        const DWORD  folder = GetSystemDirectoryW(system.data(), static_cast<DWORD>(system.size()));
        system.resize(folder < system.size() ? folder : 0);
        shell = system + L"\\cmd.exe";
    }
    return L"\"" + shell + L"\" /d /v:off /s /c \"" + command + L"\"";
}

std::string lastError() {
    return std::system_category().message(static_cast<int>(GetLastError()));
}

std::vector<DWORD> processesIn(HANDLE job) {
    using List = JOBOBJECT_BASIC_PROCESS_ID_LIST;
    // List holds one id itself.
    std::vector<char> bytes(sizeof(List) + (FIRST_IDS - 1) * sizeof(ULONG_PTR));
    for (;;) {
        auto* list = reinterpret_cast<List*>(bytes.data());
        const DWORD size = static_cast<DWORD>(bytes.size());
        if (QueryInformationJobObject(job, JobObjectBasicProcessIdList, list, size, nullptr)) {
            return {list->ProcessIdList, list->ProcessIdList + list->NumberOfProcessIdsInList};
        }
        if (GetLastError() != ERROR_MORE_DATA) return {};
        bytes.resize(sizeof(List) + list->NumberOfAssignedProcesses * sizeof(ULONG_PTR));
    }
}

std::string spawn(
    Program& started,
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir
) {
    std::string why;
    std::wstring line = commandLine(program, args, why);
    const std::wstring dir = workingDir.wstring();
    if (line.empty()) return why;

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    std::array<HANDLE, PIPES> readEnds  = {};
    std::array<HANDLE, PIPES> writeEnds = {};
    for (size_t which = 0; which < PIPES; ++which) {
        if (!CreatePipe(&readEnds[which], &writeEnds[which], &inherit, PIPE_BYTES)) {
            const std::string error = lastError();
            for (size_t made = 0; made < which; ++made) {
                CloseHandle(readEnds[made]);
                CloseHandle(writeEnds[made]);
            }
            return "no pipe to read it by: " + error;
        }
        SetHandleInformation(readEnds[which], HANDLE_FLAG_INHERIT, 0);
    }
    HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ, &inherit, OPEN_EXISTING, 0, nullptr);

    STARTUPINFOEXW startup{};

    startup.StartupInfo.cb         = sizeof(startup);
    startup.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput  = nothing;
    startup.StartupInfo.hStdOutput = writeEnds[static_cast<size_t>(Pipe::Answer)];
    startup.StartupInfo.hStdError  = writeEnds[static_cast<size_t>(Pipe::Errors)];

    // It inherits these alone: any other handle this process left inheritable, as another ChildProcess's pipe while it starts, would stay open as long as this program runs.
    HANDLE inherited[] = {startup.StartupInfo.hStdOutput, startup.StartupInfo.hStdError, nothing};
    const DWORD listed = nothing == INVALID_HANDLE_VALUE ? 2 : 3;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<char> attributes(bytes);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    const bool made = InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes);
    const bool only = made && UpdateProcThreadAttribute(
        startup.lpAttributeList,
        0,
        PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        inherited,
        listed * sizeof(HANDLE),
        nullptr,
        nullptr
    );

    // Created suspended, so it is in the job before it can start anything of its own; one the job does not hold is ended, as stop() could not reach what it starts.
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    PROCESS_INFORMATION info{};
    // Made only once the list is, so the error said is the list's when it is refused.
    const HANDLE job     = only ? CreateJobObjectW(nullptr, nullptr) : nullptr;
    const bool   limited = job && SetInformationJobObject(
        job,
        JobObjectExtendedLimitInformation,
        &limits,
        sizeof(limits)
    );
    const bool created = limited && CreateProcessW(
        nullptr,
        line.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
        nullptr,
        dir.empty() ? nullptr : dir.c_str(),
        &startup.StartupInfo,
        &info
    );
    const bool held    = created && AssignProcessToJobObject(job, info.hProcess);
    const bool resumed = held && ResumeThread(info.hThread) != static_cast<DWORD>(-1);
    const std::string error = resumed ? std::string() : lastError();
    if (made) DeleteProcThreadAttributeList(startup.lpAttributeList);
    for (const HANDLE writeEnd : writeEnds) CloseHandle(writeEnd);
    if (nothing != INVALID_HANDLE_VALUE) CloseHandle(nothing);
    if (created) CloseHandle(info.hThread);
    if (!resumed) {
        if (created) {
            TerminateProcess(info.hProcess, 1);
            CloseHandle(info.hProcess);
        }
        for (const HANDLE readEnd : readEnds) CloseHandle(readEnd);
        if (job) CloseHandle(job);
        return error;
    }

    started.process = info.hProcess;
    started.job     = job;
    started.pipes   = readEnds;
    return {};
}

bool ask(Program& program) {
    // Each process of the job that asks whether it should stop holds the event named for it. Each is held open while asked, so its id names no other process, and an id reused outside the job since the list was read is not asked. The full query right, as some systems' IsProcessInJob ask, though its documentation names the limited one.
    bool asked = false;
    for (const DWORD id : processesIn(program.job)) {
        const HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, id);
        if (!process) continue;
        BOOL ours = FALSE;
        if (IsProcessInJob(process, program.job, &ours) && ours) {
            const std::wstring name = stopEventName(id);
            if (const HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str())) {
                asked = SetEvent(event) || asked;
                CloseHandle(event);
            }
        }
        CloseHandle(process);
    }
    return asked;
}

bool runs(Program& program) {
    return !processesIn(program.job).empty();
}

void end(Program& program) {
    TerminateJobObject(program.job, 1);
}

DWORD readSome(Program& program, size_t which, DWORD most, const Keep& keep) {
    HANDLE& pipe = program.pipes[which];
    DWORD   held = 0;
    DWORD   got  = 0;
    char    buffer[READ_BYTES];

    const bool  open   = PeekNamedPipe(pipe, nullptr, 0, nullptr, &held, nullptr);
    const DWORD wanted = std::min<DWORD>({held, most, static_cast<DWORD>(READ_BYTES)});
    if (open && wanted == 0) return 0;
    if (!open || !ReadFile(pipe, buffer, wanted, &got, nullptr) || got == 0) {
        CloseHandle(pipe);
        pipe = nullptr;
        return 0;
    }
    keep(static_cast<Pipe>(which), std::string_view(buffer, got));
    return got;
}

bool readWithin(Program& program, const Keep& keep, int waitMs) {
    // Peeked, never read blocking: what the program started may hold a pipe open, quiet or busy, long after the program exited. Quiet pipes wait on the program instead, which its exit ends early.
    bool read = false;
    bool open = false;
    for (size_t which = 0; which < PIPES; ++which) {
        if (!program.pipes[which]) continue;
        read = readSome(program, which, static_cast<DWORD>(READ_BYTES), keep) > 0 || read;
        open = open || program.pipes[which] != nullptr;
    }
    if (open && !read) WaitForSingleObject(program.process, static_cast<DWORD>(waitMs));
    return open;
}

void readHeld(Program& program, const Keep& keep) {
    for (size_t which = 0; which < PIPES; ++which) {
        DWORD left = 0;
        if (!program.pipes[which]) continue;
        if (!PeekNamedPipe(program.pipes[which], nullptr, 0, nullptr, &left, nullptr)) continue;
        while (left > 0) {
            const DWORD got = readSome(program, which, left, keep);
            if (got == 0) break;
            left -= got;
        }
    }
}

std::optional<int> exitOf(Program& program, bool wait) {
    if (WaitForSingleObject(program.process, wait ? INFINITE : 0) == WAIT_TIMEOUT) return std::nullopt;
    DWORD code = 0;
    return GetExitCodeProcess(program.process, &code) ? static_cast<int>(code) : -1;
}

void release(Program& program) {
    for (const HANDLE pipe : program.pipes) {
        if (pipe) CloseHandle(pipe);
    }
    CloseHandle(program.process);
    CloseHandle(program.job);
}

} // namespace

#else

namespace {

[[noreturn]] void failStart(int status) {
    const int error = errno;
    // Nothing is left to tell if even this fails.
    const ssize_t told = write(status, &error, sizeof(error));
    static_cast<void>(told);
    _exit(127);
}

std::string spawn(
    Program& started,
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir
) {
    // Everything the child needs is made here: between fork and exec it may not allocate.
    const std::string exe = program.string();
    const std::string dir = workingDir.string();
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe.c_str()));
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);

    // Its pipes, by Pipe, then the status pipe, which the exec that starts the program closes: one that fails writes its errno there first.
    std::array<std::array<int, 2>, PIPES + 1> made{};
    for (size_t i = 0; i < made.size(); ++i) {
        if (pipe2(made[i].data(), O_CLOEXEC) != 0) {
            const int error = errno;
            for (size_t j = 0; j < i; ++j) {
                close(made[j][0]);
                close(made[j][1]);
            }
            return std::string("no pipe to read it by: ") + std::strerror(error);
        }
    }
    const std::array<int, 2>& errors = made[static_cast<size_t>(Pipe::Errors)];
    const std::array<int, 2>& output = made[static_cast<size_t>(Pipe::Answer)];
    const std::array<int, 2>& status = made[PIPES];

    // How many descriptors there may be, for a kernel whose close_range cannot mark them: getrlimit is not one a forked child may call.
    rlimit files{};
    const int most = getrlimit(RLIMIT_NOFILE, &files) == 0 ? static_cast<int>(files.rlim_cur) : 0;

    const pid_t parent  = getpid();
    const pid_t pid     = fork();
    const int forkError = pid < 0 ? errno : 0;
    if (pid == 0) {
        // A group of its own, so stop() reaches everything it starts.
        setpgid(0, 0);
        // No signal blocked, and SIGTERM and SIGPIPE at their defaults, whatever this process does with them, as a program keeps both through exec: SIGTERM so stop() and this process's death reach it, and until then this process's handler, which would only note it, does not; SIGPIPE so a program writing to a reader that has gone ends, as it expects to. What else this process ignores the program ignores too, as a shell passes it on.
        std::signal(SIGTERM, SIG_DFL);
        std::signal(SIGPIPE, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        // Asked to stop when the thread that forked it ends, as it does when this process dies: the program alone, not its group.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(127);
        // No input: this process's may be a terminal, which stops a reader of another group, or a pipe that never ends.
        const int nothing = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (nothing < 0) failStart(status[1]);
        // Each end copied above the standard three first: with this process's own closed, the system gave the pipes those numbers, and a dup2 onto one would close an end not yet put in place, or leave one already on its own number closed at exec. The status pipe needs no copy: made after four ends took any of the three that were free, it is above them.
        const int standard[] = {nothing, output[1], errors[1]};
        int above[3] = {};
        for (int fd = 0; fd < 3; ++fd) above[fd] = fcntl(standard[fd], F_DUPFD_CLOEXEC, 3);
        for (int fd = 0; fd < 3; ++fd) {
            if (above[fd] < 0 || dup2(above[fd], fd) < 0) failStart(status[1]);
        }
        if (!dir.empty() && chdir(dir.c_str()) != 0) failStart(status[1]);
        // Nothing of this process's but the three: what it left open without close-on-exec closes at exec too.
#if defined(SYS_close_range) && defined(CLOSE_RANGE_CLOEXEC)
        const bool marked = syscall(SYS_close_range, 3u, ~0u, CLOSE_RANGE_CLOEXEC) == 0;
#else
        const bool marked = false;
#endif
        for (int fd = 3; !marked && fd < most; ++fd) fcntl(fd, F_SETFD, FD_CLOEXEC);
        execv(exe.c_str(), argv.data());
        failStart(status[1]);
    }
    for (const std::array<int, 2>& pipe : made) close(pipe[1]);
    if (pid < 0) {
        for (const std::array<int, 2>& pipe : made) close(pipe[0]);
        return std::strerror(forkError);
    }

    // Nothing to read once the program has started; an errno when it could not.
    int     error = 0;
    ssize_t told  = 0;
    do {
        told = read(status[0], &error, sizeof(error));
    } while (told < 0 && errno == EINTR);
    close(status[0]);
    if (told == static_cast<ssize_t>(sizeof(error))) {
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        for (size_t which = 0; which < PIPES; ++which) close(made[which][0]);
        return std::strerror(error);
    }

    started.pid = pid;
    for (size_t which = 0; which < PIPES; ++which) started.pipes[which] = made[which][0];
    return {};
}

bool ask(Program& program) {
    // Every process of the group hears SIGTERM: one that does not handle it ends at once.
    return kill(-program.pid, SIGTERM) == 0;
}

bool runs(Program& program) {
    // Reaped here or by release(), never by the reader: until then its id is its group's, and after, what is left of the group holds it.
    if (!program.reaped) program.reaped = waitpid(program.pid, nullptr, WNOHANG) != 0;
    return !program.reaped || kill(-program.pid, 0) == 0;
}

void end(Program& program) {
    kill(-program.pid, SIGKILL);
}

size_t readSome(Program& program, size_t which, size_t most, const Keep& keep) {
    int&    pipe = program.pipes[which];
    ssize_t got  = 0;
    char    buffer[READ_BYTES];
    do {
        got = read(pipe, buffer, std::min(most, READ_BYTES));
    } while (got < 0 && errno == EINTR);
    if (got <= 0) {
        close(pipe);
        pipe = -1;
        return 0;
    }
    keep(static_cast<Pipe>(which), std::string_view(buffer, static_cast<size_t>(got)));
    return static_cast<size_t>(got);
}

bool readWithin(Program& program, const Keep& keep, int waitMs) {
    // poll passes over a pipe that has ended, at -1.
    std::array<pollfd, PIPES> waiting{};
    for (size_t which = 0; which < PIPES; ++which) waiting[which] = {program.pipes[which], POLLIN, 0};
    int ready = 0;
    do {
        ready = poll(waiting.data(), waiting.size(), waitMs);
    } while (ready < 0 && errno == EINTR);
    if (ready < 0) return false;

    bool open = false;
    for (size_t which = 0; which < PIPES; ++which) {
        if (waiting[which].revents != 0) readSome(program, which, READ_BYTES, keep);
        open = open || program.pipes[which] >= 0;
    }
    return open;
}

void readHeld(Program& program, const Keep& keep) {
    for (size_t which = 0; which < PIPES; ++which) {
        int held = 0;
        if (program.pipes[which] < 0 || ioctl(program.pipes[which], FIONREAD, &held) != 0) continue;
        for (size_t left = held > 0 ? static_cast<size_t>(held) : 0; left > 0;) {
            const size_t got = readSome(program, which, left, keep);
            if (got == 0) break;
            left -= got;
        }
    }
}

std::optional<int> exitOf(Program& program, bool wait) {
    // Left unreaped: the reader never reaps.
    const int options = WEXITED | WNOWAIT | (wait ? 0 : WNOHANG);
    siginfo_t info{};
    int asked = 0;
    do {
        info.si_pid = 0;
        asked       = waitid(P_PID, static_cast<id_t>(program.pid), &info, options);
    } while (asked < 0 && errno == EINTR);
    if (asked < 0) return -1;
    if (info.si_pid != program.pid) return std::nullopt;
    return info.si_code == CLD_EXITED ? info.si_status : -1;
}

void release(Program& program) {
    while (!program.reaped && waitpid(program.pid, nullptr, 0) < 0 && errno == EINTR) {}
    for (const int pipe : program.pipes) {
        if (pipe >= 0) close(pipe);
    }
}

} // namespace

#endif

} // namespace Vkm::Platform
