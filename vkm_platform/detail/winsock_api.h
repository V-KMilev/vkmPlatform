#pragma once

// The only way to Winsock, with the same macros set as windows_api.h sets. Not through that header: winsock2.h uses the word "far", which it takes away.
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

    #include <winsock2.h>
    #include <ws2tcpip.h>  // socklen_t
#endif
