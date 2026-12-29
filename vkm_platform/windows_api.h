#pragma once

// The only way to the Windows headers, but for Winsock (detail/winsock_api.h). A source that needs more of them, such as shlobj.h, includes them after this one.
//
// - NTDDI_VERSION is Windows 10 1809, so the headers name the calls of a pseudo console, which came with it. A call that an older Windows lacks is looked up and not linked, or no program with it would start there.
// - NOGDI keeps out GDI's macros, which take names that constants use, such as ERROR.
// - NOMINMAX may already be defined: MinGW's libstdc++ defines it.
// - far, near and pascal are undefined at the end, so a header that uses them, such as mmsystem.h, cannot come after this one.

#if defined(_WIN32)
    #ifndef NTDDI_VERSION
        #define NTDDI_VERSION 0x0A000006
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef NOGDI
        #define NOGDI
    #endif

    #include <windows.h>

    #undef far
    #undef near
    #undef pascal

namespace Vkm::Platform::Detail {

inline constexpr size_t LONGEST_PATH = 32768;  ///< The longest path Windows takes, in UTF-16 units with its NUL.

} // namespace Vkm::Platform::Detail
#endif
