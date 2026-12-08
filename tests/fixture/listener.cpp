// A program for the suite to start and stop. As a host's frame does, it asks each few milliseconds whether it should stop, and says so when it is asked; given "deaf" it never asks. Either way it says it has started, and ends by itself after ten seconds. What it says goes to its standard error, and what it answers to its standard output. Given "leave" and a file, it first starts a copy of itself, given "late" and the file, that hears no asking and, a second on, writes "finished" there and ends. Given "flood" it writes to both without a pause, ten seconds long; given "spill" it starts a copy of itself given "flood" and, a moment on, says on both it is exiting and exits with 4. Given "both" and a file, it answers and says by turns, and once the file is there, does so once more and ends. Given "load" and a library, it first loads a copy of it and never asks, so stop() ends it with the copy loaded, as a crash would. Given "where", it answers the folder it is in and ends. Given "hand" and a file, it starts a copy of itself given "heed" and the file, which writes "listening" there once it asks, and "asked" when it is asked; it exits once the copy listens. Given "input", it answers whether its input ended at once ("ended"), gave it something ("read") or could not be read ("failed").

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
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
    #include <sys/syscall.h>
    #include <unistd.h>
#endif

#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/file_lock.h"
#include "vkm_platform/process/this_process.h"

namespace {

void startCopy(char* self, const char* mode, char* file) {
#if defined(_WIN32)
    std::string line = std::string("\"") + self + "\" " + mode;
    if (file) line += std::string(" \"") + file + "\"";
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &info)) {
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    }
#else
    char* args[] = {self, const_cast<char*>(mode), file, nullptr};
    if (fork() == 0) {
        execv(self, args);
        _exit(127);
    }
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
    if (argc > 1 && std::strcmp(argv[1], "input") == 0) {
        const int read = std::getchar();
        std::printf("%s\n", read != EOF ? "read" : std::feof(stdin) ? "ended" : "failed");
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
    if (argc > 2 && std::strcmp(argv[1], "claim") == 0 && !claim.emplace(argv[2]).held()) return 6;

    Vkm::Platform::DynamicLibrary library;
    const bool loads = argc > 2 && std::strcmp(argv[1], "load") == 0;
    if (loads && !library.loadCopy(argv[2])) return 6;

    const bool listens = argc < 2 || (std::strcmp(argv[1], "deaf") != 0 && !loads);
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
