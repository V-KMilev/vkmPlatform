// A program for the suite to start and stop. As a host's frame does, it asks each few milliseconds whether it should stop, and says so when it is asked; given "deaf" it never asks. Either way it says it has started, and ends by itself after ten seconds. What it says goes to its standard error, and what it answers to its standard output. Given "leave" and a file, it first starts a copy of itself, given "late" and the file, that hears no asking and, a second on, writes "finished" there and ends. Given "flood" it writes to both without a pause, ten seconds long; given "spill" it starts a copy of itself given "flood" and, a moment on, says on both it is exiting and exits with 4. Given "both" and a file, it answers and says by turns, and once the file is there, does so once more and ends. Given "load" and a library, it first loads a copy of it and never asks, so stop() ends it with the copy loaded, as a crash would. Given "where", it answers the folder it is in and ends. Given "hand" and a file, it starts a copy of itself given "heed" and the file, which writes "listening" there once it asks, and "asked" when it is asked; it exits once the copy listens. Given "crash", a folder, a library and a symbol, it reports its crashes in the folder and calls the symbol, which crashes; given "abort" and a folder, it reports its crashes there and aborts. Either given "handed" last, it first has a handler of its own for both, which says "handed on" in its answer and ends the process: what reportCrashes hands the crash to. Given "overflow", a folder and a library, it reports its crashes in the folder and overflows its stack in the library's vkmFixtureOverflow, or with "worker" last, a pool worker's stack. Given "input", it answers whether its input ended at once ("ended"), gave it something ("read") or could not be read ("failed"). Given "fail", it tells the person running it that it stops, and exits with 3.

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <unistd.h>
#endif

#include "vkm_platform/process/dynamic_library.h"
#include "vkm_platform/process/failure.h"
#include "vkm_platform/process/this_process.h"
#include "vkm_platform/threading/thread_pool.h"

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

// Said in one write of the system's, past the C library's buffers and its way of writing, which may split it: MinGW's printf, which libstdc++ asks for, writes an unbuffered stream a character at a time, and an fwrite to one may be more than one write.
void sayWhole(bool answer, const char* said) {
#if defined(_WIN32)
    DWORD wrote = 0;
    WriteFile(GetStdHandle(answer ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE), said, static_cast<DWORD>(std::strlen(said)), &wrote, nullptr);
#else
    const ssize_t wrote = write(answer ? STDOUT_FILENO : STDERR_FILENO, said, std::strlen(said));
    static_cast<void>(wrote);
#endif
}

// Said from inside a crash's handling, so past the C library's buffers.
void sayHandedOn() {
    sayWhole(true, "handed on\n");
}

#if defined(_WIN32)
LONG WINAPI onExceptionBefore(EXCEPTION_POINTERS*) {
    sayHandedOn();
    // Ended with the exception's code, as the system would end it, with no debugger or error report asked for.
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

extern "C" void onCrashBefore(int signal) {
    sayHandedOn();
    // The system's default is back, as Windows' C runtime puts it back before a handler runs and SA_RESETHAND does here: a fault ends the process as it comes again, and an abort here at once.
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

} // namespace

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
    if (argc > 2 && std::strcmp(argv[1], "both") == 0) {
        // Each answer flushed before the next line is said, so the two pipes take them in turn.
        const auto turn = [](int i) {
            std::printf("answer %d\n", i);
            std::fflush(stdout);
            std::fprintf(stderr, "said %d\n", i);
        };
        turn(1);
        turn(2);
        for (int i = 0; i < 1000 && readFile(argv[2]).empty(); ++i) {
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
        for (int i = 0; i < 1000 && readFile(argv[2]) != "listening"; ++i) {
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
        std::this_thread::sleep_for(std::chrono::seconds(5));
        return 7;
    }
    if (argc > 1 && std::strcmp(argv[1], "input") == 0) {
        const int read = std::getchar();
        std::printf("%s\n", read != EOF ? "read" : std::feof(stdin) ? "ended" : "failed");
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "abort") == 0) {
        if (argc > 3 && std::strcmp(argv[3], "handed") == 0) handBefore();
        Vkm::Platform::reportCrashes(argv[2], "The suite's listener, aborting");
        std::abort();
    }
    if (argc > 1 && std::strcmp(argv[1], "fail") == 0) {
        Vkm::Platform::showFailure("The listener stops", "the suite asked it to fail");
        return 3;
    }
    if (argc > 2 && std::strcmp(argv[1], "heed") == 0) {
        Vkm::Platform::listenForStop();
        std::ofstream(argv[2]) << "listening";
        for (int i = 0; i < 1000 && !Vkm::Platform::stopRequested(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (Vkm::Platform::stopRequested()) std::ofstream(argv[2]) << "asked";
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "spill") == 0) {
        startCopy(argv[0], "flood", nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        // Whole on each, so the flood's writes land around it, not inside it.
        sayWhole(true, "exiting\n");
        sayWhole(false, "exiting\n");
        return 4;
    }
    if (argc > 2 && std::strcmp(argv[1], "leave") == 0) {
#if !defined(_WIN32)
        // Ignored from before the copy runs, as an ignored signal stays so through exec; listenForStop() below listens for this program alone.
        std::signal(SIGTERM, SIG_IGN);
#endif
        startCopy(argv[0], "late", argv[2]);
    }

    Vkm::Platform::DynamicLibrary library;
    const bool loads = argc > 2 && std::strcmp(argv[1], "load") == 0;
    if (loads && !library.loadCopy(argv[2])) return 6;

    const bool listens = argc < 2 || (std::strcmp(argv[1], "deaf") != 0 && !loads);
    if (listens) Vkm::Platform::listenForStop();
    std::fprintf(stderr, "started\n");
    for (int i = 0; i < 1000; ++i) {
        if (listens && Vkm::Platform::stopRequested()) {
            std::fprintf(stderr, "asked to stop\n");
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 5;
}
