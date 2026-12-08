#pragma once

#include <string>

namespace Vkm::Platform {

/**
 * @brief The name of the Windows event that asks process @p pid to stop, as SIGTERM does on Linux.
 *
 * The name is in the session's own Local\ namespace, so only a parent in the same session finds it.
 *
 * @param pid The process the event asks to stop.
 * @return Local\vkm-stop-<pid>.
 */
inline std::wstring stopEventName(unsigned long pid) { return L"Local\\vkm-stop-" + std::to_wstring(pid); }

} // namespace Vkm::Platform
