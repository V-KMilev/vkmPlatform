#include "vkm_platform/detail/program_start.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <system_error>

#if defined(_WIN32)
    #include <cwchar>
#else
    #include <cerrno>
    #include <climits>
    #include <csignal>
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

namespace Vkm::Platform::Detail {

namespace {

using Clock = std::chrono::steady_clock;

template<typename Text>
bool holdsNul(const Text& text) {
    return text.find(typename Text::value_type()) != Text::npos;
}

} // namespace

std::string resolve(Command& command) {
    std::error_code unresolved;
    const std::filesystem::path absolute = std::filesystem::absolute(command.program, unresolved);
    if (!unresolved) command.program = absolute;

    // All of these reach the system as C strings, which end at the first NUL.
    const auto cutsShort = [](const auto& variable) { return holdsNul(variable.first) || holdsNul(variable.second); };
    const bool cut = holdsNul(command.program.native()) || holdsNul(command.workingDir.native())
        || std::any_of(command.args.begin(), command.args.end(), holdsNul<std::string>)
        || std::any_of(command.environment.begin(), command.environment.end(), cutsShort);
    return cut ? "the program, its folder, an argument or a variable holds a NUL, which would cut it short" : "";
}

std::string refusal(const Command& command, const std::string& why) {
    const std::string in = command.workingDir.empty() ? std::string() : " in " + command.workingDir.string();
    return "could not start " + command.program.string() + in + ": " + why + "\n";
}

std::chrono::milliseconds leftOf(std::chrono::milliseconds most, Clock::time_point begun) {
    return most - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begun);
}

#if defined(_WIN32)

namespace {

std::wstring wide(const std::string& text) {
    return std::filesystem::path(text).wstring();
}

std::wstring quoted(const std::wstring& arg, bool always) {
    // The way CommandLineToArgvW reads it back.
    if (!always && !arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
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

// Of cmd.exe, by its full name: a bare one would be looked for in the program's and the working folder first.
std::wstring commandShell() {
    std::wstring shell(GetEnvironmentVariableW(L"ComSpec", nullptr, 0), L'\0');
    const DWORD length = GetEnvironmentVariableW(L"ComSpec", shell.data(), static_cast<DWORD>(shell.size()));
    shell.resize(length < shell.size() ? length : 0);
    if (!shell.empty()) return shell;
    std::wstring system(GetSystemDirectoryW(nullptr, 0), L'\0');
    const DWORD folder = GetSystemDirectoryW(system.data(), static_cast<DWORD>(system.size()));
    system.resize(folder < system.size() ? folder : 0);
    return system + L"\\cmd.exe";
}

std::wstring commandLine(const Command& command, std::string& why) {
    // cmd.exe runs a batch file. It reads the line again, so every word is quoted, and a word that holds a character it acts on even inside quotes is refused. /s makes it strip the outer quotes and run the rest as written, and /v:off keeps a ! as written. Windows drops the dots and spaces at the end of a name and then looks at its last four characters, so "x.bat." and ".bat" are batch files too.
    std::wstring name = command.program.filename().wstring();
    while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
    const wchar_t* last = name.c_str() + (name.size() < 4 ? 0 : name.size() - 4);
    const bool batch = _wcsicmp(last, L".cmd") == 0 || _wcsicmp(last, L".bat") == 0;
    std::vector<std::wstring> words = {command.program.wstring()};
    for (const std::string& arg : command.args) words.push_back(wide(arg));

    std::wstring line;
    for (const std::wstring& word : words) {
        if (batch && word.find_first_of(L"\"%\r\n") != std::wstring::npos) {
            why = "cmd.exe, which runs it, would act on the quote, % or line break in " + std::filesystem::path(word).string();
            return {};
        }
        line += (line.empty() ? L"" : L" ") + quoted(word, batch);
    }
    return batch ? L"\"" + commandShell() + L"\" /d /v:off /s /c \"" + line + L"\"" : line;
}

// Windows wants the names in this order, and takes two that differ in case alone for one.
struct InOrder {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

// This process's environment with the command's variables in it: "name=value" after "name=value", each with its NUL, and one more at the end.
std::wstring environmentOf(const Command& command) {
    std::map<std::wstring, std::wstring, InOrder> all;
    wchar_t* ours = GetEnvironmentStringsW();
    for (const wchar_t* at = ours; at && *at; at += std::wcslen(at) + 1) {
        const std::wstring variable = at;
        // A name may begin with a =, as those that hold the folder of each drive do.
        const size_t end = variable.find(L'=', 1);
        if (end != std::wstring::npos) all[variable.substr(0, end)] = variable.substr(end + 1);
    }
    if (ours) FreeEnvironmentStringsW(ours);
    for (const auto& [name, value] : command.environment) {
        if (value.empty()) all.erase(wide(name));
        else               all[wide(name)] = wide(value);
    }
    std::wstring block;
    for (const auto& [name, value] : all) block += name + L"=" + value + L'\0';
    return block + L'\0';
}

} // namespace

std::string spawn(
    PROCESS_INFORMATION& created,
    const Command& command,
    const std::array<HANDLE, 3>& given,
    const Attribute& attribute,
    DWORD flags
) {
    std::string why;
    std::wstring line = commandLine(command, why);
    if (!why.empty()) return why;
    std::wstring environment = environmentOf(command);
    const std::wstring dir   = command.workingDir.wstring();

    STARTUPINFOEXW startup{};

    startup.StartupInfo.cb         = sizeof(startup);
    startup.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput  = given[0];
    startup.StartupInfo.hStdOutput = given[1];
    startup.StartupInfo.hStdError  = given[2];

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<char> attributes(bytes);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    const bool made  = InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes);
    const bool taken = made && UpdateProcThreadAttribute(
        startup.lpAttributeList,
        0,
        attribute.name,
        attribute.value,
        attribute.size,
        nullptr,
        nullptr
    );
    const bool done = taken && CreateProcessW(
        nullptr,
        line.data(),
        nullptr,
        nullptr,
        attribute.name == PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        flags | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
        environment.data(),
        dir.empty() ? nullptr : dir.c_str(),
        &startup.StartupInfo,
        &created
    );
    why = done ? "" : lastError();
    if (made) DeleteProcThreadAttributeList(startup.lpAttributeList);
    return why;
}

std::string lastError() {
    return std::system_category().message(static_cast<int>(GetLastError()));
}

void closeHandle(HANDLE& handle) {
    if (handle) CloseHandle(handle);
    handle = nullptr;
}

#else

namespace {

int openPidfd(pid_t pid) {
    // glibc has a function for it only from 2.36 on.
    return static_cast<int>(syscall(SYS_pidfd_open, pid, 0));
}

// This process's environment with the command's variables in it.
std::vector<std::string> environmentOf(const Command& command) {
    const auto& differ = command.environment;
    std::vector<std::string> variables;
    for (char** at = environ; at && *at; ++at) {
        const std::string variable = *at;
        const std::string name     = variable.substr(0, variable.find('='));
        const bool kept = std::none_of(differ.begin(), differ.end(), [&](const auto& other) { return other.first == name; });
        if (kept) variables.push_back(variable);
    }
    for (const auto& [name, value] : differ) {
        if (!value.empty()) variables.push_back(name + "=" + value);
    }
    return variables;
}

std::vector<char*> pointersTo(const std::vector<std::string>& texts) {
    std::vector<char*> pointers;
    for (const std::string& text : texts) pointers.push_back(const_cast<char*>(text.c_str()));
    pointers.push_back(nullptr);
    return pointers;
}

[[noreturn]] void failStart(int status) {
    const int error = errno;
    // If even this write fails, there is no way left to report the error.
    const ssize_t told = write(status, &error, sizeof(error));
    static_cast<void>(told);
    _exit(127);
}

} // namespace

std::string spawn(Started& started, const Command& command, const std::array<int, 3>& given, Leads leads) {
    // Nothing is started where its end could not be waited for, so the kernel is first asked for a pidfd of this process.
    int known = openPidfd(getpid());
    if (known < 0) {
        const int error = errno;
        return error == ENOSYS ? "it takes Linux 5.3 or later" : std::string("no pidfd to wait for its end by: ") + std::strerror(error);
    }
    closeEnd(known);

    // Everything the child needs is made here, because it may not allocate.
    const std::string dir = command.workingDir.string();
    std::vector<std::string> words = {command.program.string()};
    words.insert(words.end(), command.args.begin(), command.args.end());
    const std::vector<std::string> variables = environmentOf(command);
    const std::vector<char*> argv = pointersTo(words);
    const std::vector<char*> envp = pointersTo(variables);

    // The exec that starts the program closes this pipe; if a step fails, its errno is written there instead.
    std::array<int, 2> status = {-1, -1};
    if (pipe2(status.data(), O_CLOEXEC) != 0) return std::string("no pipe to hear of its start by: ") + std::strerror(errno);

    // How many descriptors there may be, for a kernel whose close_range cannot mark them.
    rlimit files{};
    getrlimit(RLIMIT_NOFILE, &files);

    // Until the program runs, the child shares this process's memory and this thread waits. So nothing is copied, where a fork of a process that holds gigabytes would take longer than a frame. The child may make system calls and nothing else. No signal may reach it before it has reset them all, as a handler of this process would run in the shared memory.
    sigset_t all;
    sigset_t before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);
    const pid_t parent = getpid();
    const pid_t pid    = vfork();
    if (pid == 0) {
        // Copy each end above descriptor 2 first. If this process's own standard three were closed, these may have those numbers, and a dup2 onto one would close an end not yet in place.
        const int ends[] = {given[0], given[1], given[2], status[1]};
        int above[4]     = {};
        for (int i = 0; i < 4; ++i) {
            above[i] = fcntl(ends[i], F_DUPFD_CLOEXEC, 3);
            if (above[i] < 0) failStart(status[1]);
        }
        const int told = above[3];
        for (int fd = 0; fd < 3; ++fd) {
            if (dup2(above[fd], fd) < 0) failStart(told);
        }
        if (leads == Leads::Session) {
            if (setsid() < 0 || ioctl(STDIN_FILENO, TIOCSCTTY, 0) != 0) failStart(told);
        } else {
            setpgid(0, 0);
            // The kernel sends this SIGTERM when the thread that started the program ends, and so also when this process dies. It reaches only the program, not its group.
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            if (getppid() != parent) _exit(127);
        }
        // A program keeps its parent's blocked and ignored signals through exec.
        for (int number = 1; number < NSIG; ++number) signal(number, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        if (!dir.empty() && chdir(dir.c_str()) != 0) failStart(told);
        // Close-on-exec for every descriptor above 2, so the program keeps nothing that this process left open.
#if defined(SYS_close_range) && defined(CLOSE_RANGE_CLOEXEC)
        const bool marked = syscall(SYS_close_range, 3u, ~0u, CLOSE_RANGE_CLOEXEC) == 0;
#else
        const bool marked = false;
#endif
        for (rlim_t fd = 3; !marked && fd < files.rlim_cur; ++fd) fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
        execve(argv[0], argv.data(), envp.data());
        failStart(told);
    }
    const int refused = pid < 0 ? errno : 0;
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
    closeEnd(status[1]);
    if (pid < 0) {
        closeEnd(status[0]);
        return std::strerror(refused);
    }

    // This reads nothing when the program has started, and an errno when it has not.
    int     error = 0;
    ssize_t told  = 0;
    do {
        told = read(status[0], &error, sizeof(error));
    } while (told < 0 && errno == EINTR);
    closeEnd(status[0]);
    started.pid    = pid;
    started.exited = told == static_cast<ssize_t>(sizeof(error)) ? -1 : openPidfd(pid);
    started.reaped = false;
    if (started.exited >= 0) return {};

    // Another thread may have taken the last free descriptor since the program started, so it is ended.
    if (error == 0) {
        error = errno;
        kill(-pid, SIGKILL);
    }
    reap(started);
    return std::strerror(error);
}

bool exitsWithin(const Started& started, std::chrono::milliseconds most) {
    const Clock::time_point begun = Clock::now();
    pollfd exit{started.exited, POLLIN, 0};
    for (auto left = most;; left = leftOf(most, begun)) {
        const auto wait = std::clamp<std::chrono::milliseconds::rep>(left.count(), 0, INT_MAX);
        if (poll(&exit, 1, static_cast<int>(wait)) > 0) return true;
        if (wait == 0) return false;
    }
}

int exitCodeOf(const Started& started) {
    // WNOWAIT leaves the program unreaped.
    siginfo_t info{};
    const bool told = waitid(P_PID, static_cast<id_t>(started.pid), &info, WEXITED | WNOWAIT | WNOHANG) == 0;
    return told && info.si_code == CLD_EXITED ? info.si_status : -1;
}

void reap(Started& started) {
    while (!started.reaped && waitpid(started.pid, nullptr, 0) < 0 && errno == EINTR) {}
    started.reaped = true;
}

void closeEnd(int& end) {
    if (end >= 0) close(end);
    end = -1;
}

#endif

} // namespace Vkm::Platform::Detail
