#pragma once

#include <string>

namespace Vkm::Platform {

/**
 * @brief On Windows, the event a process that listens for a stop (listenForStop) waits on, and ChildProcess::stop sets: Windows' SIGTERM.
 *
 * In the session's own Local\ namespace, where a parent in the same session finds it by this name.
 *
 * @param pid The process the event is for.
 * @return Its name, Local\vkm-stop-<pid>.
 */
inline std::wstring stopEventName(unsigned long pid) { return L"Local\\vkm-stop-" + std::to_wstring(pid); }

} // namespace Vkm::Platform
