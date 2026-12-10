#pragma once

// The one way the library's sources, and glfw_api.h, reach the Windows headers: one that needs more than these (shlobj.h, dbghelp.h, timeapi.h) includes it after this one. NOGDI keeps GDI out: nothing here draws with it, and its macros (ERROR among them) take names a constant is spelled with. The defines are guarded because MinGW libstdc++ already defines NOMINMAX. minwindef.h's far, near and pascal macros are undefined after, so a header that spells them, as mmsystem.h's do, cannot come after this one. Everything is inside a _WIN32 guard, so any platform includes it.

#if defined(_WIN32)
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
#endif
