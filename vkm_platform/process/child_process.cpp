#include "vkm_platform/process/child_process.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <functional>
#include <string_view>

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
    #include <sys/socket.h>
    #include <unistd.h>
#endif

#include "vkm_platform/detail/program_start.h"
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
    Started                started;           ///< The reader never reaps it, because a reaped program's id may no longer name its group.
    std::array<int, PIPES> pipes = {-1, -1};  ///< The ends this process reads, indexed by Pipe; -1 once a pipe has ended.
    int                    input = -1;        ///< The end this process writes; -1 when the input is empty or has ended.
};

#endif

namespace {

using Detail::Program;

using Keep = std::function<void(Pipe pipe, std::string_view bytes)>;

using Clock = std::chrono::steady_clock;

// Each platform defines these calls below. open() returns why the program did not start, or nothing once it has. ask() returns whether it asked anything to stop. endsWithin() returns whether all that was asked has ended. readNext() sleeps until a pipe holds something or the program has exited, and returns false once it has. writeAll() returns whether all was written in time. endInput() may be called when there is none.

std::string open(Program& opened, const Detail::Command& command, bool talks);
bool writeAll(Program& program, std::string_view bytes, std::chrono::milliseconds most);
void endInput(Program& program);
bool ask(Program& program);
bool endsWithin(Program& program, std::chrono::milliseconds grace);
void end(Program& program);
bool readNext(Program& program, const Keep& keep);
void readHeld(Program& program, const Keep& keep);
int exitOf(Program& program);
void release(Program& program);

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

    Detail::Command command{program, args, workingDir, {}};
    auto opened     = std::make_unique<Program>();
    std::string why = Detail::resolve(command);
    if (why.empty()) why = open(*opened, command, talks);
    if (why.empty()) {
        m_program = std::move(opened);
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
    m_output = Detail::refusal(command, why);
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

std::string open(Program& opened, const Detail::Command& command, bool talks) {
    std::array<HANDLE, PIPES> writeEnds = {};
    HANDLE given = nullptr;
    const auto made = [&] {
        for (size_t which = 0; which < PIPES; ++which) {
            if (!makeReading(opened.pipes[which], writeEnds[which])) return false;
        }
        if (talks) return makePipe(PIPE_ACCESS_OUTBOUND, opened.input, given);
        SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        const HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ, &inherit, OPEN_EXISTING, 0, nullptr);
        if (nothing != INVALID_HANDLE_VALUE) given = nothing;
        return given != nullptr;
    };
    std::string why = made() && makeJob(opened) ? "" : "no pipes or no job for it: " + Detail::lastError();

    // List the handles it may inherit, or it would also hold open every other inheritable handle of this process, such as the pipe of another ChildProcess that is starting.
    const HANDLE answer = writeEnds[static_cast<size_t>(Pipe::Answer)];
    const HANDLE errors = writeEnds[static_cast<size_t>(Pipe::Errors)];
    HANDLE inherited[] = {given, answer, errors};
    const Detail::Attribute only = {PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited)};
    PROCESS_INFORMATION info{};
    // Created suspended, so it is in the job before it can start anything. If the job cannot hold it, it is ended, because stop() could not reach what it starts.
    if (why.empty()) why = Detail::spawn(info, command, {given, answer, errors}, only, CREATE_SUSPENDED | CREATE_NO_WINDOW);
    opened.process = info.hProcess;
    if (why.empty() && (!AssignProcessToJobObject(opened.job, info.hProcess) || ResumeThread(info.hThread) == static_cast<DWORD>(-1))) {
        why = Detail::lastError();
        TerminateProcess(info.hProcess, 1);
    }
    Detail::closeHandle(info.hThread);
    for (HANDLE& writeEnd : writeEnds) Detail::closeHandle(writeEnd);
    Detail::closeHandle(given);
    if (!why.empty()) release(opened);
    return why;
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
    Detail::closeHandle(wait.hEvent);
    return done && written == bytes.size();
}

void endInput(Program& program) {
    Detail::closeHandle(program.input);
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
    for (auto left = grace; left.count() > 0; left = Detail::leftOf(grace, asked)) {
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
    if (!reading.begun) Detail::closeHandle(reading.pipe);
}

DWORD finishRead(Reading& reading, Pipe which, const Keep& keep) {
    DWORD got = 0;
    const bool read = GetOverlappedResult(reading.pipe, &reading.wait, &got, TRUE);
    const bool open = read || GetLastError() == ERROR_OPERATION_ABORTED;
    reading.begun = false;
    if (got > 0) keep(which, std::string_view(reading.bytes, got));
    if (!open) Detail::closeHandle(reading.pipe);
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
        Detail::closeHandle(reading.pipe);
        Detail::closeHandle(reading.wait.hEvent);
    }
    endInput(program);
    Detail::closeHandle(program.process);
    Detail::closeHandle(program.job);
    Detail::closeHandle(program.told);
}

} // namespace

#else

namespace {

std::string open(Program& opened, const Detail::Command& command, bool talks) {
    // What the program gets as its input, its output and its errors.
    std::array<int, 3> given = {-1, -1, -1};
    const auto made = [&] {
        std::array<int, 2> ends = {-1, -1};
        // A socket and not a pipe, because a write to a pipe whose reader has gone raises SIGPIPE. Without a talk the program reads an empty file and not this process's input, because a terminal stops a reader of another group and a pipe may never end.
        if (talks && socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()) != 0) return false;
        opened.input = ends[0];
        given[0]     = talks ? ends[1] : ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (given[0] < 0) return false;
        for (const Pipe pipe : {Pipe::Answer, Pipe::Errors}) {
            if (pipe2(ends.data(), O_CLOEXEC) != 0) return false;
            opened.pipes[static_cast<size_t>(pipe)] = ends[0];
            given[pipe == Pipe::Answer ? 1 : 2] = ends[1];
        }
        return true;
    };
    std::string why = made() ? "" : std::string("no pipes for it: ") + std::strerror(errno);
    if (why.empty()) why = Detail::spawn(opened.started, command, given, Detail::Leads::Group);
    for (int& end : given) Detail::closeEnd(end);
    if (!why.empty()) release(opened);
    return why;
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
        const std::chrono::milliseconds left = Detail::leftOf(most, begun);
        if (errno != EAGAIN || left.count() <= 0) return false;
        pollfd room{program.input, POLLOUT, 0};
        poll(&room, 1, static_cast<int>(std::min<std::chrono::milliseconds::rep>(left.count(), INT_MAX)));
    }
    return true;
}

void endInput(Program& program) {
    Detail::closeEnd(program.input);
}

bool ask(Program& program) {
    return kill(-program.started.pid, SIGTERM) == 0;
}

bool endsWithin(Program& program, std::chrono::milliseconds grace) {
    const Clock::time_point asked = Clock::now();
    if (!Detail::exitsWithin(program.started, grace)) return false;

    // Until the program is reaped, its id still names its group. Afterwards, what is left of the group keeps the id in use.
    Detail::reap(program.started);
    // Linux does not tell when a group is empty, so each look comes after as long again as has passed, or when the grace ends.
    while (kill(-program.started.pid, 0) == 0) {
        const auto passed = Clock::now() - asked;
        if (passed >= grace) return false;
        std::this_thread::sleep_for(std::min<Clock::duration>(passed, grace - passed));
    }
    return true;
}

void end(Program& program) {
    kill(-program.started.pid, SIGKILL);
}

size_t readSome(Program& program, size_t which, size_t most, const Keep& keep) {
    int&    pipe = program.pipes[which];
    ssize_t got  = 0;
    char    buffer[READ_BYTES];
    do {
        got = read(pipe, buffer, std::min(most, READ_BYTES));
    } while (got < 0 && errno == EINTR);
    if (got <= 0) {
        Detail::closeEnd(pipe);
        return 0;
    }
    keep(static_cast<Pipe>(which), std::string_view(buffer, static_cast<size_t>(got)));
    return static_cast<size_t>(got);
}

bool readNext(Program& program, const Keep& keep) {
    // poll skips a pipe that has ended, which is -1.
    std::array<pollfd, PIPES + 1> waiting{};
    for (size_t which = 0; which < PIPES; ++which) waiting[which] = {program.pipes[which], POLLIN, 0};
    waiting[PIPES] = {program.started.exited, POLLIN, 0};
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
    // If stop() has reaped it meanwhile, its code is not told.
    return Detail::exitCodeOf(program.started);
}

void release(Program& program) {
    Detail::reap(program.started);
    for (int& pipe : program.pipes) Detail::closeEnd(pipe);
    endInput(program);
    Detail::closeEnd(program.started.exited);
}

} // namespace

#endif

} // namespace Vkm::Platform
