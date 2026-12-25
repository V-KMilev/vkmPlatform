#define VKM_LOG_CATEGORY "PLATFORM"

#include "vkm_platform/process/this_process.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <system_error>

#include "vkm_log/logger.h"

#include "vkm_platform/detail/stop_event.h"
#include "vkm_platform/windows_api.h"

// shlobj.h needs the Windows headers first.
#if defined(_WIN32)
    #include <shlobj.h>
#endif

namespace Vkm::Platform {

namespace {

std::atomic<bool> g_stopRequested{false};  ///< A signal handler sets it, so it must be lock-free.

extern "C" void onStopSignal(int) { g_stopRequested.store(true, std::memory_order_relaxed); }

#if defined(_WIN32)
BOOL WINAPI onConsoleEvent(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && event != CTRL_CLOSE_EVENT) return FALSE;
    g_stopRequested.store(true, std::memory_order_relaxed);
    // The process ends when the handler for a closing console returns, so hold it here while the program leaves.
    if (event == CTRL_CLOSE_EVENT) Sleep(INFINITE);
    return TRUE;
}

void CALLBACK onStopEvent(void*, BOOLEAN) { g_stopRequested.store(true, std::memory_order_relaxed); }
#endif

#if defined(_WIN32)
std::filesystem::path envPath(const wchar_t* name) {
    const wchar_t* value = ::_wgetenv(name);
    return (value && *value) ? std::filesystem::path(value) : std::filesystem::path{};
}
#else
std::filesystem::path envPath(const char* name) {
    const char* value = std::getenv(name);
    return (value && *value) ? std::filesystem::path(value) : std::filesystem::path{};
}

std::filesystem::path xdgDir(const char* variable, const std::filesystem::path& underHome) {
    const std::filesystem::path xdg = envPath(variable);
    // The XDG Base Directory spec says to ignore a relative path.
    if (xdg.is_absolute()) return xdg;
    const std::filesystem::path home = envPath("HOME");
    return home.empty() ? std::filesystem::path{} : home / underHome;
}
#endif

} // namespace

std::filesystem::path executableDir() {
#if defined(_WIN32)
    // GetModuleFileNameW cuts a name that does not fit the buffer, and where long paths are on a name can be longer than MAX_PATH.
    std::wstring name(MAX_PATH, L'\0');
    for (;;) {
        const DWORD size = static_cast<DWORD>(name.size());
        const DWORD len  = ::GetModuleFileNameW(nullptr, name.data(), size);
        if (len > 0 && len < size) return std::filesystem::path(name.substr(0, len)).parent_path();
        if (len == 0 || size >= Detail::LONGEST_PATH) break;
        name.resize(size * 2);
    }
    LOG_ERROR("The executable's own path cannot be read (error %lu)", ::GetLastError());
    return {};
#else
    std::error_code ec;
    const std::filesystem::path name = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) {
        LOG_ERROR("The executable's own path cannot be read: %s", ec.message().c_str());
        return {};
    }
    return name.parent_path();
#endif
}

std::filesystem::path userConfigDir() {
#if defined(_WIN32)
    return envPath(L"APPDATA");
#else
    return xdgDir("XDG_CONFIG_HOME", ".config");
#endif
}

std::filesystem::path userStateDir() {
#if defined(_WIN32)
    return envPath(L"LOCALAPPDATA");
#else
    return xdgDir("XDG_STATE_HOME", std::filesystem::path(".local") / "state");
#endif
}

std::filesystem::path userDocumentsDir() {
#if defined(_WIN32)
    PWSTR named = nullptr;
    const bool found = SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &named));
    const std::filesystem::path documents = found ? std::filesystem::path(named) : std::filesystem::path{};
    CoTaskMemFree(named);
    return documents;
#else
    return envPath("HOME");
#endif
}

void attachParentConsole() {
#if defined(_WIN32)
    const auto given = [](DWORD stream) {
        const HANDLE handle = GetStdHandle(stream);
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    };
    const bool outGiven = given(STD_OUTPUT_HANDLE);
    const bool errGiven = given(STD_ERROR_HANDLE);
    if (GetConsoleWindow() == nullptr && !(outGiven && errGiven) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        if (!outGiven) static_cast<void>(std::freopen("CONOUT$", "w", stdout));
        if (!errGiven) static_cast<void>(std::freopen("CONOUT$", "w", stderr));
    }
#endif
}

void listenForStop() {
    static const bool s_listening = [] {
        std::signal(SIGINT, onStopSignal);
        std::signal(SIGTERM, onStopSignal);
#if defined(_WIN32)
        SetConsoleCtrlHandler(onConsoleEvent, TRUE);
        // The event stays open as long as the process runs, because a parent finds it by name.
        const std::wstring name = stopEventName(GetCurrentProcessId());
        const HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
        HANDLE wait = nullptr;
        const bool heard = stop != nullptr
            && RegisterWaitForSingleObject(&wait, stop, onStopEvent, nullptr, INFINITE, WT_EXECUTEONLYONCE);
        if (!heard) {
            LOG_WARNING(
                "Cannot hear ChildProcess::stop (error %lu): it will end this process without asking",
                GetLastError()
            );
        }
#else
        // nohup starts a program with it ignored, and that stays.
        if (std::signal(SIGHUP, SIG_IGN) != SIG_IGN) std::signal(SIGHUP, onStopSignal);
#endif
        return true;
    }();
    static_cast<void>(s_listening);
}

bool stopRequested() {
    return g_stopRequested.load(std::memory_order_relaxed);
}

} // namespace Vkm::Platform
