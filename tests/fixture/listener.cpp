// A program for the suite to start and stop. Its first argument picks what it does. What it says goes to its standard error, and what it answers to its standard output.
//
// Without a mode it says "started", checks every 10 ms whether it should stop, says so when it is asked and exits with 0. Otherwise it ends by itself after two minutes, with 5. Four modes change that:
//
// - "claim" and a file: first claims the file, and never checks for a stop.
// - "deaf" never checks for a stop.
// - "leave" and a file: first starts a copy of itself in mode "late" that ignores a stop.
// - "load" and a library: first loads a copy of the library, and never checks for a stop.
//
// The other modes do one thing and end:
//
// - "late" and a file: waits one second and writes "finished" into the file.
// - "flood": writes to both outputs without a pause for ten seconds.
// - "much": writes 1 MiB of 'x' and then "last" to each output.
// - "mute" and a file: closes both outputs and writes "mute" into the file. Once the file says "go", it exits with 4.
// - "spill": starts a copy of itself in mode "flood", says "exiting" on both outputs a moment later, and exits with 4.
// - "both" and a file: answers and speaks in turns. Once the file is there, it does so one last time.
// - "where": answers the folder its executable is in.
// - "hand" and a file: starts a copy of itself in mode "heed", and exits once the copy listens for a stop.
// - "heed" and a file: writes "listening" into the file once it listens for a stop, and "asked" when it is asked.
// - "input": answers whether its input ended at once ("ended"), gave it something ("read") or could not be read ("failed").
// - "echo": answers each line of its input with "heard " and the line, until its input ends.
// - "terminal": answers whether its input and both outputs are a terminal, then the terminal's size, now and each time it has another. Then it does what each line of its input says: "tell" and a variable answers its value, "wait" and a file waits for the file, "flood" and a file answers the numbers from 10000 to 39999 and then makes the file, "keep" and a file writes the other lines into it, "open" and a file starts a copy of itself in mode "late" outside of the terminal, as a browser would be, and "end" answers "last words" and exits with 4. Any other line is answered as in "echo".
// - "fail": tells the person running it that it stops, and exits with 3.
// - "exit" and a thread: calls `exit` with 4 on its "main" thread while a pool worker sleeps in a task, or on the "worker" itself.
// - "own": a thread makes the objects "a", "b" and one that makes "c" as it is destroyed, and then the main thread makes "m". Each answers its name as it is destroyed.
//
// Four modes crash, after reportCrashes() with the folder they are given:
//
// - "crash", a folder, a library and a symbol: calls the symbol, which crashes.
// - "abort" and a folder: aborts.
// - "overflow", a folder and a library: overflows its stack in the library's vkmFixtureOverflow. With "worker" last, a pool worker's stack overflows instead.
// - "slow", a folder and a library: crashes in the library. A second thread aborts once the report's first write has begun. That write waits until the abort waits for the report, and the next one until it waits again. Linux only.
//
// With "handed" last, "crash" and "abort" first install a handler of their own, which answers "handed on" and ends the process.

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <thread>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <climits>
    #include <cstdint>
    #include <ctime>
    #include <linux/futex.h>
    #include <poll.h>
    #include <sys/ioctl.h>
    #include <sys/syscall.h>
    #include <unistd.h>
#endif

#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/failure.h"
#include "vkm_platform/process/file_lock.h"
#include "vkm_platform/process/this_process.h"
#include "vkm_platform/threading/thread_pool.h"

namespace {

void startCopy(char* self, const char* mode, const char* file, bool outside = false) {
#if defined(_WIN32)
    std::string line = std::string("\"") + self + "\" " + mode;
    if (file) line += std::string(" \"") + file + "\"";
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, outside ? DETACHED_PROCESS : 0, nullptr, nullptr, &startup, &info)) {
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
#else
    char* args[]     = {self, const_cast<char*>(mode), const_cast<char*>(file), nullptr};
    const pid_t copy = fork();
    if (copy == 0) {
        if (outside) setsid();
        execv(self, args);
        _exit(127);
    }
    while (outside && getsid(copy) != copy) std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
}

std::string readFile(const char* path) {
    std::ifstream file(path);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// One system call, because the C library may split the text: MinGW's printf writes an unbuffered stream one character at a time.
void sayWhole(bool answer, const char* said) {
#if defined(_WIN32)
    DWORD wrote = 0;
    WriteFile(GetStdHandle(answer ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE), said, static_cast<DWORD>(std::strlen(said)), &wrote, nullptr);
#else
    const ssize_t wrote = write(answer ? STDOUT_FILENO : STDERR_FILENO, said, std::strlen(said));
    static_cast<void>(wrote);
#endif
}

std::string terminalSize() {
#if defined(_WIN32)
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) return "no size";
    return std::to_string(info.srWindow.Right - info.srWindow.Left + 1) + "x" + std::to_string(info.srWindow.Bottom - info.srWindow.Top + 1);
#else
    winsize size{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) return "no size";
    return std::to_string(size.ws_col) + "x" + std::to_string(size.ws_row);
#endif
}

bool allAreTerminals() {
#if defined(_WIN32)
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode)
        && GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode)
        && GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode);
#else
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && isatty(STDERR_FILENO);
#endif
}

#if defined(_WIN32)
// Wine gives a program in a pseudo console no standard handles, so the program opens the console's.
void openConsoleOnWine() {
    if (!GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) return;
    const auto console = [](const wchar_t* name) {
        return CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    };
    SetStdHandle(STD_INPUT_HANDLE, console(L"CONIN$"));
    SetStdHandle(STD_OUTPUT_HANDLE, console(L"CONOUT$"));
    SetStdHandle(STD_ERROR_HANDLE, console(L"CONOUT$"));
    static_cast<void>(std::freopen("CONIN$", "r", stdin));
}

// What a program says as its console closes has to be drawn by a console that is ending.
BOOL WINAPI sayClosing(DWORD event) {
    if (event == CTRL_CLOSE_EVENT) sayWhole(true, "closing\n");
    return FALSE;
}
#endif

int inTerminal(char* self) {
#if defined(_WIN32)
    openConsoleOnWine();
    SetConsoleCtrlHandler(sayClosing, TRUE);
#endif
    sayWhole(true, allAreTerminals() ? "in a terminal\n" : "in no terminal\n");
    std::thread([] {
        for (std::string said;; std::this_thread::sleep_for(std::chrono::milliseconds(5))) {
            const std::string size = terminalSize();
            if (size == said) continue;
            said = size;
            sayWhole(true, ("size " + size + "\n").c_str());
        }
    }).detach();
    std::string heard;
    for (std::string line; std::getline(std::cin, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string order = line.substr(0, line.find(' '));
        const std::string about = order == line ? "" : line.substr(order.size() + 1);
        if (order == "end") break;
        if (order == "tell") {
            const char* value = std::getenv(about.c_str());
            sayWhole(true, (about + " is " + (value ? value : "gone") + "\n").c_str());
        } else if (order == "wait") {
            while (!std::filesystem::exists(about)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else if (order == "flood") {
            std::string numbers;
            for (int number = 10000; number < 40000; ++number) {
                numbers += std::to_string(number) + "\n";
                if (number % 1000 != 999) continue;
                sayWhole(true, numbers.c_str());
                numbers.clear();
            }
            std::ofstream(about) << "written";
        } else if (order == "keep") {
            std::ofstream(about, std::ios::binary) << heard;
        } else if (order == "open") {
            startCopy(self, "late", about.c_str(), true);
            sayWhole(true, "it is open\n");
        } else {
            heard += line + "\n";
            sayWhole(true, ("heard " + line + "\n").c_str());
        }
    }
    sayWhole(true, "last words\n");
    std::_Exit(4);
}

struct Named {
    const char* name;

    ~Named() { sayWhole(true, name); }
};

struct MakesAnother {
    ~MakesAnother() { thread_local const Named t_another{"c"}; }
};

#if defined(__MINGW32__) && !defined(__clang__)
// Only GCC for Windows allocates a thread's own objects. Windows takes back a block of more than a megabyte as soon as it is freed, so a destructor that comes after that ends the program.
struct Large {
    std::array<int, (2 << 20) / sizeof(int)> values{};

    ~Large() {
        if (values.back() != 7) std::_Exit(5);
    }
};
#endif

// This runs while a crash is handled, so it goes past the C library's buffers.
void sayHandedOn() {
    sayWhole(true, "handed on\n");
}

#if defined(_WIN32)
LONG WINAPI onExceptionBefore(EXCEPTION_POINTERS*) {
    sayHandedOn();
    // The process ends with the exception's code, but no debugger or error report is asked for.
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

extern "C" void onCrashBefore(int signal) {
    sayHandedOn();
    // The system's default handler is back by now: Windows' C runtime restores it before a handler runs, and SA_RESETHAND does so here. A fault happens again when this returns; an abort has to be repeated.
    if (signal == SIGABRT) std::abort();
}

void handBefore() {
#if defined(_WIN32)
    SetUnhandledExceptionFilter(onExceptionBefore);
    std::signal(SIGABRT, onCrashBefore);
#else
    struct sigaction before{};

    before.sa_handler = onCrashBefore;
    before.sa_flags   = SA_RESETHAND;
    sigemptyset(&before.sa_mask);
    sigaction(SIGSEGV, &before, nullptr);
    sigaction(SIGABRT, &before, nullptr);
#endif
}

#if !defined(_WIN32)
std::atomic<bool>     g_slow{false};   ///< Whether the main thread's writes wait for the second crash.
std::atomic<bool>     g_begun{false};  ///< Whether the first of those writes has begun.
std::atomic<uint32_t> g_writes{0};     ///< How many of those writes have begun.
std::atomic<uint32_t> g_rests{0};      ///< How many waits for the report the second crash has begun.
#endif

} // namespace

#if !defined(_WIN32)
// In place of the C library's, for the report's writes in mode "slow". The second write comes after the second crash saw the first one's step, and after one whole wait of it.
extern "C" ssize_t write(int file, const void* bytes, size_t size) {
    if (g_slow.load() && syscall(SYS_gettid) == getpid()) {
        g_begun.store(true);
        const uint32_t written = g_writes.fetch_add(1);
        for (uint32_t rests = g_rests.load(); written < 2 && rests <= written; rests = g_rests.load()) {
            syscall(SYS_futex, &g_rests, FUTEX_WAIT_PRIVATE, rests, nullptr, nullptr, 0);
        }
    }
    return syscall(SYS_write, file, bytes, size);
}

// In place of the C library's, so that the slow writes see each wait of the second crash.
extern "C" int poll(pollfd* files, nfds_t count, int timeout) {
    if (g_slow.load() && count == 0 && syscall(SYS_gettid) != getpid()) {
        g_rests.fetch_add(1);
        syscall(SYS_futex, &g_rests, FUTEX_WAKE_PRIVATE, INT_MAX, nullptr, nullptr, 0);
    }
    const timespec span{timeout / 1000, timeout % 1000 * 1000000L};
    return static_cast<int>(syscall(SYS_ppoll, files, count, timeout < 0 ? nullptr : &span, nullptr, 0));
}
#endif

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "where") == 0) {
        std::printf("%s\n", Vkm::Platform::executableDir().string().c_str());
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "flood") == 0) {
        static const std::string s_block(65536, 'x');
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < until) {
            std::fwrite(s_block.data(), 1, s_block.size(), stdout);
            std::fwrite(s_block.data(), 1, s_block.size(), stderr);
        }
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "much") == 0) {
        const std::string much(1 << 20, 'x');
        for (FILE* output : {stdout, stderr}) {
            std::fwrite(much.data(), 1, much.size(), output);
            std::fputs("last\n", output);
        }
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "mute") == 0) {
        std::fclose(stdout);
        std::fclose(stderr);
        std::ofstream(argv[2]) << "mute";
        for (int i = 0; i < 12000 && readFile(argv[2]) != "go"; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return 4;
    }
    if (argc > 2 && std::strcmp(argv[1], "both") == 0) {
        // Flushed before the next line is said, so the two pipes fill in turns.
        const auto turn = [](int i) {
            std::printf("answer %d\n", i);
            std::fflush(stdout);
            std::fprintf(stderr, "said %d\n", i);
        };
        turn(1);
        turn(2);
        for (int i = 0; i < 12000 && readFile(argv[2]).empty(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        turn(3);
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "late") == 0) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::ofstream(argv[2]) << "finished";
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "hand") == 0) {
        startCopy(argv[0], "heed", argv[2]);
        for (int i = 0; i < 12000 && readFile(argv[2]) != "listening"; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return 0;
    }
    if (argc > 4 && std::strcmp(argv[1], "crash") == 0) {
        if (argc > 5 && std::strcmp(argv[5], "handed") == 0) handBefore();
        Vkm::Platform::reportCrashes(argv[2], "The suite's listener, crashing");
        Vkm::Platform::DynamicLibrary library;
        if (!library.load(argv[3])) return 6;
        reinterpret_cast<void (*)()>(library.symbol(argv[4]))();
        return 7;
    }
    if (argc > 3 && std::strcmp(argv[1], "overflow") == 0) {
        Vkm::Platform::reportCrashes(argv[2], "The suite's listener, overflowing");
        Vkm::Platform::DynamicLibrary library;
        if (!library.load(argv[3])) return 6;
        const auto overflow = reinterpret_cast<int (*)(int)>(library.symbol("vkmFixtureOverflow"));
        if (argc < 5 || std::strcmp(argv[4], "worker") != 0) return overflow(0);
        Vkm::Platform::addTask([overflow] { overflow(0); });
        std::this_thread::sleep_for(std::chrono::minutes(2));
        return 7;
    }
#if !defined(_WIN32)
    if (argc > 3 && std::strcmp(argv[1], "slow") == 0) {
        Vkm::Platform::reportCrashes(argv[2], "The suite's listener, crashing slowly");
        Vkm::Platform::DynamicLibrary library;
        if (!library.load(argv[3])) return 6;
        std::thread([] {
            while (!g_begun.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            std::abort();
        }).detach();
        g_slow.store(true);
        reinterpret_cast<void (*)()>(library.symbol("vkmFixtureCrash"))();
        return 7;
    }
#endif
    if (argc > 1 && std::strcmp(argv[1], "input") == 0) {
        const int read = std::getchar();
        std::printf("%s\n", read != EOF ? "read" : std::feof(stdin) ? "ended" : "failed");
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "echo") == 0) {
        for (std::string line; std::getline(std::cin, line);) std::cout << "heard " << line << std::endl;
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "terminal") == 0) return inTerminal(argv[0]);
    if (argc > 2 && std::strcmp(argv[1], "abort") == 0) {
        if (argc > 3 && std::strcmp(argv[3], "handed") == 0) handBefore();
        Vkm::Platform::reportCrashes(argv[2], "The suite's listener, aborting");
        std::abort();
    }
    if (argc > 1 && std::strcmp(argv[1], "fail") == 0) {
        Vkm::Platform::showFailure("The listener stops", "the suite asked it to fail");
        return 3;
    }
    if (argc > 2 && std::strcmp(argv[1], "exit") == 0) {
        const bool onWorker = std::strcmp(argv[2], "worker") == 0;
        std::atomic<bool> begun{false};
        const auto sleepToTheEnd = [] {
            std::this_thread::sleep_for(std::chrono::minutes(2));
            std::_Exit(5);
        };
        Vkm::Platform::addTask([&begun, onWorker, sleepToTheEnd] {
            if (onWorker) std::exit(4);
            begun.store(true);
            sleepToTheEnd();
        });
        if (onWorker) sleepToTheEnd();
        while (!begun.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::exit(4);
    }
    if (argc > 1 && std::strcmp(argv[1], "own") == 0) {
        std::thread([] {
#if defined(__MINGW32__) && !defined(__clang__)
            thread_local Large t_large;
            t_large.values.back() = 7;
#endif
            thread_local const Named        t_first{"a"};
            thread_local const Named        t_second{"b"};
            thread_local const MakesAnother t_third;
        }).join();
        thread_local const Named t_main{"m"};
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "heed") == 0) {
        Vkm::Platform::listenForStop();
        std::ofstream(argv[2]) << "listening";
        for (int i = 0; i < 12000 && !Vkm::Platform::stopRequested(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (Vkm::Platform::stopRequested()) std::ofstream(argv[2]) << "asked";
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "spill") == 0) {
        startCopy(argv[0], "flood", nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        // One write each, so the flood's text lands around the line and not inside it.
        sayWhole(true, "exiting\n");
        sayWhole(false, "exiting\n");
        // Static destructors, such as a profiler's, would delay the exit while the flood is still read.
        std::_Exit(4);
    }
    if (argc > 2 && std::strcmp(argv[1], "leave") == 0) {
#if !defined(_WIN32)
        // An ignored signal stays ignored through exec. listenForStop() below then listens for this program alone.
        std::signal(SIGTERM, SIG_IGN);
#endif
        startCopy(argv[0], "late", argv[2]);
    }

    std::optional<Vkm::Platform::FileLock> claim;
    const bool claims = argc > 2 && std::strcmp(argv[1], "claim") == 0;
    if (claims && !claim.emplace(argv[2]).held()) return 6;

    Vkm::Platform::DynamicLibrary library;
    const bool loads = argc > 2 && std::strcmp(argv[1], "load") == 0;
    if (loads && !library.loadCopy(argv[2])) return 6;

    const bool listens = argc < 2 || (std::strcmp(argv[1], "deaf") != 0 && !claims && !loads);
    if (listens) Vkm::Platform::listenForStop();
    std::fprintf(stderr, "started\n");
    for (int i = 0; i < 12000; ++i) {
        if (listens && Vkm::Platform::stopRequested()) {
            std::fprintf(stderr, "asked to stop\n");
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 5;
}
