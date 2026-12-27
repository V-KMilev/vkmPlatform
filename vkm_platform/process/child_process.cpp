#include "vkm_platform/process/child_process.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <functional>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
    #include <atomic>
    #include <cstdint>
#else
    #include <cerrno>
    #include <climits>
    #include <csignal>
    #include <cstring>
    #include <fcntl.h>
    #include <poll.h>
    #include <sys/ioctl.h>
    #include <sys/prctl.h>
    #include <sys/resource.h>
    #include <sys/socket.h>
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
    Errors,  ///< Standard error.
    Answer,  ///< Standard output.
    Count
};

constexpr size_t PIPES = static_cast<size_t>(Pipe::Count);

constexpr size_t READ_BYTES = 64 * 1024;  ///< The most one read takes. It is what a pipe holds on Linux by default, and what one is asked to hold on Windows, so one read empties it.

#if defined(_WIN32)
struct Reading {
    HANDLE     pipe  = nullptr;    ///< Null once the pipe has ended.
    OVERLAPPED wait  = {};         ///< Its event is set once the read under way has finished.
    bool       begun = false;      ///< Whether a read is under way, which then owns wait and bytes.
    char       bytes[READ_BYTES];
};
#endif

} // namespace

#if defined(_WIN32)

struct Detail::Program {
    HANDLE                     process = nullptr;
    HANDLE                     job     = nullptr;  ///< Holds the program and everything it starts.
    HANDLE                     told    = nullptr;  ///< The completion port where the job says that the last process in it has ended.
    std::array<Reading, PIPES> pipes;              ///< Indexed by Pipe.
    HANDLE                     input   = nullptr;  ///< The end this process writes; null when the input is empty or has ended.
};

#else

static_assert(PIPES == 2, "a Program's pipes start at -1, one each");

struct Detail::Program {
    pid_t                  pid    = 0;         ///< Also the id of its group, for as long as it is not reaped.
    int                    exited = -1;        ///< A pidfd, which can be read once the program has exited.
    std::array<int, PIPES> pipes  = {-1, -1};  ///< The ends this process reads, indexed by Pipe; -1 once a pipe has ended.
    int                    input  = -1;        ///< The end this process writes; -1 when the input is empty or has ended.
    bool                   reaped = false;     ///< The reader never reaps it, because a reaped program's id may no longer name its group.
};

#endif

namespace {

using Detail::Program;

using Keep = std::function<void(Pipe pipe, std::string_view bytes)>;

using Clock = std::chrono::steady_clock;

// Each platform defines these calls below. spawn() returns why the program did not start, or nothing once it has. ask() returns whether it asked anything to stop. endsWithin() returns whether all that was asked has ended. readNext() sleeps until a pipe holds something or the program has exited, and returns false once it has. writeAll() returns whether all was written in time. endInput() may be called when there is none.

std::string spawn(
    Program& started,
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir,
    bool talks
);
bool writeAll(Program& program, std::string_view bytes, std::chrono::milliseconds most);
void endInput(Program& program);
bool ask(Program& program);
bool endsWithin(Program& program, std::chrono::milliseconds grace);
void end(Program& program);
bool readNext(Program& program, const Keep& keep);
void readHeld(Program& program, const Keep& keep);
int exitOf(Program& program);
void release(Program& program);

std::chrono::milliseconds leftOf(std::chrono::milliseconds grace, Clock::time_point asked) {
    return grace - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - asked);
}

template<typename Text>
bool holdsNul(const Text& text) {
    return text.find(typename Text::value_type()) != Text::npos;
}

} // namespace

ChildProcess::ChildProcess(std::chrono::milliseconds grace) : m_grace(grace) {}

ChildProcess::~ChildProcess() {
    stop();
}

bool ChildProcess::start(
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir
) {
    return begin(program, args, workingDir, false);
}

bool ChildProcess::converse(
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir
) {
    return begin(program, args, workingDir, true);
}

bool ChildProcess::begin(
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir,
    bool talks
) {
    // After stop() no reader runs, so the shared members need no lock until the next one is made.
    stop();
    m_output.clear();
    m_answer.clear();
    m_exitCode = -1;

    // The absolute path is what the program gets as argv[0], because a program may find itself by it.
    std::error_code unresolved;
    const std::filesystem::path absolute = std::filesystem::absolute(program, unresolved);
    const std::filesystem::path found    = unresolved ? program : absolute;

    // All of these reach the system as C strings, which end at the first NUL.
    const bool cut = holdsNul(program.native()) || holdsNul(workingDir.native())
        || std::any_of(args.begin(), args.end(), holdsNul<std::string>);
    auto started    = std::make_unique<Program>();
    std::string why = cut
        ? "the program, its folder or an argument holds a NUL, which would cut it short"
        : spawn(*started, found, args, workingDir, talks);
    if (why.empty()) {
        m_program = std::move(started);
        m_running = true;
        try {
            m_reader = std::thread(&ChildProcess::readUntilExit, this);
            return true;
        } catch (const std::exception& error) {
            // With no thread to read it, its pipes would fill and nobody would notice its exit.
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

bool ChildProcess::write(std::string_view bytes) {
    if (!m_program) return false;
    if (writeAll(*m_program, bytes, m_grace)) return true;
    endInput(*m_program);
    return false;
}

void ChildProcess::stop() {
    if (!m_program) return;
    Program& program  = *m_program;
    const bool ending = running();
    endInput(program);

    // The group is asked even when the program has exited, because what it started may still run.
    if (!ask(program) || !endsWithin(program, m_grace)) end(program);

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

std::string ChildProcess::takeAnswer() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string out;
    out.swap(m_answer);
    return out;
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
    Program& program = *m_program;
    const Keep keep = [this](Pipe pipe, std::string_view bytes) {
        std::lock_guard<std::mutex> lock(m_mutex);
        (pipe == Pipe::Answer ? m_answer : m_output).append(bytes);
    };

    while (readNext(program, keep)) {}
    // A daemon the program left behind may hold a pipe open forever, so what the pipes hold now is the last of what the program wrote.
    readHeld(program, keep);
    const int code = exitOf(program);

    std::lock_guard<std::mutex> lock(m_mutex);
    m_exitCode = code;
    m_running  = false;
}

#if defined(_WIN32)

namespace {

std::wstring quoted(const std::wstring& arg) {
    // The way CommandLineToArgvW reads it back.
    if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    size_t slashes   = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        // Backslashes before a quote are doubled, and the quote gets one of its own.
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
    // cmd.exe runs a batch file. It reads the line again, so every word is quoted, and a word that holds a character it acts on even inside quotes is refused. /s makes it strip the outer quotes and run the rest as written, and /v:off keeps a ! as written. Windows drops the dots and spaces at the end of a name and then looks at its last four characters, so "x.bat." and ".bat" are batch files too.
    std::wstring name = program.filename().wstring();
    while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
    const wchar_t* last = name.c_str() + (name.size() < 4 ? 0 : name.size() - 4);
    const bool batch = _wcsicmp(last, L".cmd") == 0 || _wcsicmp(last, L".bat") == 0;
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

    // Without ComSpec, name the system's own cmd.exe by its full path: a bare name would be looked for in the program's and the working folder first.
    std::wstring shell(GetEnvironmentVariableW(L"ComSpec", nullptr, 0), L'\0');
    const DWORD length = GetEnvironmentVariableW(L"ComSpec", shell.data(), static_cast<DWORD>(shell.size()));
    shell.resize(length < shell.size() ? length : 0);
    if (shell.empty()) {
        std::wstring system(GetSystemDirectoryW(nullptr, 0), L'\0');
        const DWORD folder = GetSystemDirectoryW(system.data(), static_cast<DWORD>(system.size()));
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
    // List itself has room for one id. For more, the job says how many it holds.
    std::vector<char> bytes(sizeof(List));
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

void closeHandle(HANDLE& handle) {
    if (handle) CloseHandle(handle);
    handle = nullptr;
}

// With PIPE_ACCESS_INBOUND this process reads from @p ours, and with PIPE_ACCESS_OUTBOUND it writes to it.
bool makePipe(DWORD access, HANDLE& ours, HANDLE& theirs) {
    // Nothing can wait on an anonymous pipe, so this one has a name. The counter's address tells it from the names of another copy of this library in the process.
    static std::atomic<unsigned> s_made{0};
    const std::wstring name = L"\\\\.\\pipe\\vkm-child-" + std::to_wstring(GetCurrentProcessId())
        + L"-" + std::to_wstring(reinterpret_cast<uintptr_t>(&s_made)) + L"-" + std::to_wstring(++s_made);
    const HANDLE pipe = CreateNamedPipeW(
        name.c_str(),
        access | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
        1,
        static_cast<DWORD>(READ_BYTES),
        static_cast<DWORD>(READ_BYTES),
        0,
        nullptr
    );
    if (pipe == INVALID_HANDLE_VALUE) return false;
    ours = pipe;

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const DWORD does = access == PIPE_ACCESS_INBOUND ? GENERIC_WRITE : GENERIC_READ;
    const HANDLE end = CreateFileW(name.c_str(), does, 0, &inherit, OPEN_EXISTING, 0, nullptr);
    if (end == INVALID_HANDLE_VALUE) return false;
    theirs = end;
    return true;
}

bool makeReading(Reading& reading, HANDLE& writeEnd) {
    reading.wait.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return reading.wait.hEvent && makePipe(PIPE_ACCESS_INBOUND, reading.pipe, writeEnd);
}

bool makeJob(Program& started) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    started.job                             = CreateJobObjectW(nullptr, nullptr);
    started.told                            = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    if (!started.job || !started.told) return false;
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT tell{started.job, started.told};
    return SetInformationJobObject(started.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
        && SetInformationJobObject(started.job, JobObjectAssociateCompletionPortInformation, &tell, sizeof(tell));
}

std::string spawn(
    Program& started,
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir,
    bool talks
) {
    std::string why;
    std::wstring line = commandLine(program, args, why);
    const std::wstring dir = workingDir.wstring();
    if (line.empty()) return why;

    std::array<HANDLE, PIPES> writeEnds = {};
    for (size_t which = 0; which < PIPES; ++which) {
        if (makeReading(started.pipes[which], writeEnds[which])) continue;
        const std::string error = lastError();
        for (HANDLE& writeEnd : writeEnds) closeHandle(writeEnd);
        release(started);
        return "no pipe to read it by: " + error;
    }
    HANDLE given = nullptr;
    if (!talks) {
        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        const HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ, &inherit, OPEN_EXISTING, 0, nullptr);
        if (nothing != INVALID_HANDLE_VALUE) given = nothing;
    } else if (!makePipe(PIPE_ACCESS_OUTBOUND, started.input, given)) {
        const std::string error = lastError();
        for (HANDLE& writeEnd : writeEnds) closeHandle(writeEnd);
        release(started);
        return "no pipe to write to it by: " + error;
    }

    STARTUPINFOEXW startup{};

    startup.StartupInfo.cb         = sizeof(startup);
    startup.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput  = given;
    startup.StartupInfo.hStdOutput = writeEnds[static_cast<size_t>(Pipe::Answer)];
    startup.StartupInfo.hStdError  = writeEnds[static_cast<size_t>(Pipe::Errors)];

    // List the handles it may inherit, or it would also hold open every other inheritable handle of this process, such as the pipe of another ChildProcess that is starting.
    HANDLE inherited[] = {startup.StartupInfo.hStdOutput, startup.StartupInfo.hStdError, given};
    const DWORD listed = given ? 3 : 2;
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

    // Created suspended, so it is in the job before it can start anything. If the job cannot hold it, it is ended, because stop() could not reach what it starts.
    PROCESS_INFORMATION info{};
    // Made after the list, so that a refused list reports its own error.
    const bool tells   = only && makeJob(started);
    const bool created = tells && CreateProcessW(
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
    const bool held    = created && AssignProcessToJobObject(started.job, info.hProcess);
    const bool resumed = held && ResumeThread(info.hThread) != static_cast<DWORD>(-1);
    const std::string error = resumed ? std::string() : lastError();
    if (made) DeleteProcThreadAttributeList(startup.lpAttributeList);
    for (HANDLE& writeEnd : writeEnds) closeHandle(writeEnd);
    closeHandle(given);
    started.process = info.hProcess;
    if (created) CloseHandle(info.hThread);
    if (!resumed) {
        if (created) TerminateProcess(started.process, 1);
        release(started);
    }
    return error;
}

bool writeAll(Program& program, std::string_view bytes, std::chrono::milliseconds most) {
    if (!program.input) return false;
    OVERLAPPED wait{};
    wait.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!wait.hEvent) return false;
    const bool begun = WriteFile(program.input, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr, &wait)
        || GetLastError() == ERROR_IO_PENDING;
    const DWORD left = static_cast<DWORD>(std::max<std::chrono::milliseconds::rep>(most.count(), 0));
    if (begun && WaitForSingleObject(wait.hEvent, left) != WAIT_OBJECT_0) CancelIoEx(program.input, &wait);
    DWORD written   = 0;
    const bool done = begun && GetOverlappedResult(program.input, &wait, &written, TRUE);
    closeHandle(wait.hEvent);
    return done && written == bytes.size();
}

void endInput(Program& program) {
    closeHandle(program.input);
}

bool ask(Program& program) {
    // A process that wants to be asked holds the event named for its id. It is held open while it is asked, so its id cannot pass to another one, and an id reused outside the job is skipped. Some systems' IsProcessInJob needs the full query right, although its documentation names the limited one.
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

bool endsWithin(Program& program, std::chrono::milliseconds grace) {
    // The job sends one message for each process that starts or ends in it, and this one when none is left. Windows may lose a message: then the grace runs out, and end() finds nothing to end.
    const Clock::time_point asked = Clock::now();
    for (auto left = grace; left.count() > 0; left = leftOf(grace, asked)) {
        const auto most = std::min<std::chrono::milliseconds::rep>(left.count(), INFINITE - 1);
        DWORD message = 0;
        ULONG_PTR job = 0;
        OVERLAPPED* about = nullptr;
        const bool got = GetQueuedCompletionStatus(program.told, &message, &job, &about, static_cast<DWORD>(most));
        if (got && message == JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO) return true;
        if (!got && GetLastError() != WAIT_TIMEOUT) return false;
    }
    return false;
}

void end(Program& program) {
    TerminateJobObject(program.job, 1);
}

void beginRead(Reading& reading, DWORD most) {
    reading.begun = ReadFile(reading.pipe, reading.bytes, most, nullptr, &reading.wait)
        || GetLastError() == ERROR_IO_PENDING;
    if (!reading.begun) closeHandle(reading.pipe);
}

DWORD finishRead(Reading& reading, Pipe which, const Keep& keep) {
    DWORD got = 0;
    const bool read = GetOverlappedResult(reading.pipe, &reading.wait, &got, TRUE);
    const bool open = read || GetLastError() == ERROR_OPERATION_ABORTED;
    reading.begun = false;
    if (got > 0) keep(which, std::string_view(reading.bytes, got));
    if (!open) closeHandle(reading.pipe);
    return got;
}

bool readNext(Program& program, const Keep& keep) {
    // The program comes first: the wait names the first handle that is set, and a pipe that something else fills always is.
    std::array<HANDLE, PIPES + 1> waiting = {program.process};
    DWORD count = 1;
    for (Reading& reading : program.pipes) {
        if (reading.pipe && !reading.begun) beginRead(reading, static_cast<DWORD>(READ_BYTES));
        if (reading.begun) waiting[count++] = reading.wait.hEvent;
    }
    const DWORD woke = WaitForMultipleObjects(count, waiting.data(), FALSE, INFINITE);
    if (woke == WAIT_OBJECT_0 || woke == WAIT_FAILED) return false;

    for (size_t which = 0; which < PIPES; ++which) {
        Reading& reading = program.pipes[which];
        const bool read  = reading.begun && WaitForSingleObject(reading.wait.hEvent, 0) == WAIT_OBJECT_0;
        if (read) finishRead(reading, static_cast<Pipe>(which), keep);
    }
    return true;
}

void readHeld(Program& program, const Keep& keep) {
    for (size_t which = 0; which < PIPES; ++which) {
        Reading&   reading = program.pipes[which];
        const Pipe pipe    = static_cast<Pipe>(which);
        // The read under way took what came first, or is called off.
        if (reading.begun) {
            CancelIoEx(reading.pipe, &reading.wait);
            finishRead(reading, pipe, keep);
        }
        DWORD left = 0;
        if (!reading.pipe || !PeekNamedPipe(reading.pipe, nullptr, 0, nullptr, &left, nullptr)) continue;
        while (left > 0) {
            beginRead(reading, std::min(left, static_cast<DWORD>(READ_BYTES)));
            const DWORD got = reading.begun ? finishRead(reading, pipe, keep) : 0;
            if (got == 0) break;
            left -= got;
        }
    }
}

int exitOf(Program& program) {
    DWORD code = 0;
    return GetExitCodeProcess(program.process, &code) ? static_cast<int>(code) : -1;
}

void release(Program& program) {
    for (Reading& reading : program.pipes) {
        closeHandle(reading.pipe);
        closeHandle(reading.wait.hEvent);
    }
    endInput(program);
    closeHandle(program.process);
    closeHandle(program.job);
    closeHandle(program.told);
}

} // namespace

#else

namespace {

[[noreturn]] void failStart(int status) {
    const int error = errno;
    // If even this write fails, there is no way left to report the error.
    const ssize_t told = write(status, &error, sizeof(error));
    static_cast<void>(told);
    _exit(127);
}

void closeEnd(int& end) {
    if (end >= 0) close(end);
    end = -1;
}

int openPidfd(pid_t pid) {
    // glibc has a function for it only from 2.36 on.
    return static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
}

std::string spawn(
    Program& started,
    const std::filesystem::path& program,
    const std::vector<std::string>& args,
    const std::filesystem::path& workingDir,
    bool talks
) {
    // Nothing is started where its end could not be waited for, so the kernel is first asked for a pidfd of this process.
    const int known = openPidfd(getpid());
    if (known < 0) {
        const int error = errno;
        return error == ENOSYS ? "it takes Linux 5.3 or later" : std::string("no pidfd to wait for its end by: ") + std::strerror(error);
    }
    close(known);

    // Everything the child needs is made here, because between fork and exec it may not allocate.
    const std::string exe = program.string();
    const std::string dir = workingDir.string();
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe.c_str()));
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);

    // This process's end and the program's. A socket and not a pipe, because a write to a pipe whose reader has gone raises SIGPIPE.
    std::array<int, 2> input = {-1, -1};
    if (talks && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, input.data()) != 0) {
        return std::string("no socket to write to it by: ") + std::strerror(errno);
    }

    // The status pipe comes last. The exec that starts the program closes it; if a step fails, its errno is written there instead.
    std::array<std::array<int, 2>, PIPES + 1> made{};
    for (size_t i = 0; i < made.size(); ++i) {
        if (pipe2(made[i].data(), O_CLOEXEC) != 0) {
            const int error = errno;
            for (size_t j = 0; j < i; ++j) {
                close(made[j][0]);
                close(made[j][1]);
            }
            for (int& end : input) closeEnd(end);
            return std::string("no pipe to read it by: ") + std::strerror(error);
        }
    }
    const std::array<int, 2>& errors = made[static_cast<size_t>(Pipe::Errors)];
    const std::array<int, 2>& output = made[static_cast<size_t>(Pipe::Answer)];
    const std::array<int, 2>& status = made[PIPES];

    // How many descriptors there may be, for a kernel whose close_range cannot mark them. A forked child may not call getrlimit.
    rlimit files{};
    const int most = getrlimit(RLIMIT_NOFILE, &files) == 0 ? static_cast<int>(files.rlim_cur) : 0;

    const pid_t parent  = getpid();
    const pid_t pid     = fork();
    const int forkError = pid < 0 ? errno : 0;
    if (pid == 0) {
        // A group of its own, so stop() reaches everything it starts.
        setpgid(0, 0);
        // A program keeps its parent's blocked and ignored signals through exec, so reset what matters: SIGTERM, so that stop() or the death of this process ends it, and SIGPIPE, so that it ends when its reader has gone.
        std::signal(SIGTERM, SIG_DFL);
        std::signal(SIGPIPE, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        // The kernel sends this SIGTERM when the thread that forked the program ends, and so also when this process dies. It reaches only the program, not its group.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(127);
        // Not this process's input, which may be a terminal, which stops a reader of another group, or a pipe that never ends.
        const int given = talks ? input[1] : open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (given < 0) failStart(status[1]);
        // Copy each end above descriptor 2 first. If this process's own standard three were closed, the pipes may have those numbers, and a dup2 onto one would close an end not yet in place. The status pipe needs no copy: the ends made before it took any free number below 3.
        const int standard[] = {given, output[1], errors[1]};
        int above[3] = {};
        for (int fd = 0; fd < 3; ++fd) above[fd] = fcntl(standard[fd], F_DUPFD_CLOEXEC, 3);
        for (int fd = 0; fd < 3; ++fd) {
            if (above[fd] < 0 || dup2(above[fd], fd) < 0) failStart(status[1]);
        }
        if (!dir.empty() && chdir(dir.c_str()) != 0) failStart(status[1]);
        // Close-on-exec for every descriptor above 2, so the program keeps nothing that this process left open.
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
    closeEnd(input[1]);
    if (pid < 0) {
        for (const std::array<int, 2>& pipe : made) close(pipe[0]);
        closeEnd(input[0]);
        return std::strerror(forkError);
    }

    // This reads nothing when the program has started, and an errno when it has not.
    int     error = 0;
    ssize_t told  = 0;
    do {
        told = read(status[0], &error, sizeof(error));
    } while (told < 0 && errno == EINTR);
    close(status[0]);
    const int exited = told == static_cast<ssize_t>(sizeof(error)) ? -1 : openPidfd(pid);
    if (exited < 0) {
        // Another thread may have taken the last free descriptor since the program started, so it is ended.
        if (error == 0) {
            error = errno;
            kill(-pid, SIGKILL);
        }
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
        for (size_t which = 0; which < PIPES; ++which) close(made[which][0]);
        closeEnd(input[0]);
        return std::strerror(error);
    }

    started.pid    = pid;
    started.exited = exited;
    started.input  = input[0];
    for (size_t which = 0; which < PIPES; ++which) started.pipes[which] = made[which][0];
    return {};
}

bool writeAll(Program& program, std::string_view bytes, std::chrono::milliseconds most) {
    if (program.input < 0) return false;
    const Clock::time_point begun = Clock::now();
    while (!bytes.empty()) {
        const ssize_t took = send(program.input, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        if (took >= 0) {
            bytes.remove_prefix(static_cast<size_t>(took));
            continue;
        }
        if (errno == EINTR) continue;
        const std::chrono::milliseconds left = leftOf(most, begun);
        if (errno != EAGAIN || left.count() <= 0) return false;
        pollfd room{program.input, POLLOUT, 0};
        poll(&room, 1, static_cast<int>(std::min<std::chrono::milliseconds::rep>(left.count(), INT_MAX)));
    }
    return true;
}

void endInput(Program& program) {
    closeEnd(program.input);
}

bool ask(Program& program) {
    return kill(-program.pid, SIGTERM) == 0;
}

bool endsWithin(Program& program, std::chrono::milliseconds grace) {
    const Clock::time_point asked = Clock::now();
    pollfd exit{program.exited, POLLIN, 0};
    for (auto left = grace; exit.revents == 0 && left.count() > 0; left = leftOf(grace, asked)) {
        poll(&exit, 1, static_cast<int>(std::min<std::chrono::milliseconds::rep>(left.count(), INT_MAX)));
    }
    if (exit.revents == 0) return false;

    // Until the program is reaped, its id still names its group. Afterwards, what is left of the group keeps the id in use.
    while (waitpid(program.pid, nullptr, 0) < 0 && errno == EINTR) {}
    program.reaped = true;
    // Linux does not tell when a group is empty, so each look comes after as long again as has passed, or when the grace ends.
    while (kill(-program.pid, 0) == 0) {
        const auto passed = Clock::now() - asked;
        if (passed >= grace) return false;
        std::this_thread::sleep_for(std::min<Clock::duration>(passed, grace - passed));
    }
    return true;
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
        closeEnd(pipe);
        return 0;
    }
    keep(static_cast<Pipe>(which), std::string_view(buffer, static_cast<size_t>(got)));
    return static_cast<size_t>(got);
}

bool readNext(Program& program, const Keep& keep) {
    // poll skips a pipe that has ended, which is -1.
    std::array<pollfd, PIPES + 1> waiting{};
    for (size_t which = 0; which < PIPES; ++which) waiting[which] = {program.pipes[which], POLLIN, 0};
    waiting[PIPES] = {program.exited, POLLIN, 0};
    int ready = 0;
    do {
        ready = poll(waiting.data(), waiting.size(), -1);
    } while (ready < 0 && errno == EINTR);
    if (ready < 0 || waiting[PIPES].revents != 0) return false;

    for (size_t which = 0; which < PIPES; ++which) {
        if (waiting[which].revents != 0) readSome(program, which, READ_BYTES, keep);
    }
    return true;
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

int exitOf(Program& program) {
    // WNOWAIT leaves the program unreaped. If stop() has reaped it meanwhile, its code is not told.
    siginfo_t info{};
    const bool told = waitid(P_PID, static_cast<id_t>(program.pid), &info, WEXITED | WNOWAIT | WNOHANG) == 0;
    return told && info.si_code == CLD_EXITED ? info.si_status : -1;
}

void release(Program& program) {
    while (!program.reaped && waitpid(program.pid, nullptr, 0) < 0 && errno == EINTR) {}
    for (int& pipe : program.pipes) closeEnd(pipe);
    endInput(program);
    close(program.exited);
}

} // namespace

#endif

} // namespace Vkm::Platform
