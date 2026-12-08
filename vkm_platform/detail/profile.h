#pragma once

// The library's Tracy zones, for its own sources only. The consumer turns them on by building with VKM_PLATFORM_PROFILER, which links TracyClient.
//
//   VKM_PLATFORM_ZONE("Pool/Piece");           // a string literal
//   VKM_PLATFORM_PLOT("Pool/HandOff us", us);  // a numeric series
//   VKM_PLATFORM_THREAD_NAME("Pool worker");   // names the calling thread in a capture

#ifndef VKM_PLATFORM_PROFILER
    #define VKM_PLATFORM_PROFILER 0
#endif

#if VKM_PLATFORM_PROFILER

// Tracy calls vsnprintf without including <cstdio>.
#include <cstdio>

#include <tracy/Tracy.hpp>

// __LINE__ gives each zone's variable a name of its own, so one block can hold several.
#define VKM_PLATFORM_CONCAT_(a, b) a##b
#define VKM_PLATFORM_CONCAT(a, b)  VKM_PLATFORM_CONCAT_(a, b)

#define VKM_PLATFORM_ZONE(name_literal) \
    ZoneNamedN(VKM_PLATFORM_CONCAT(vkmPlatformZone_, __LINE__), name_literal, true)
#define VKM_PLATFORM_PLOT(name_literal, value) TracyPlot(name_literal, value)
#define VKM_PLATFORM_THREAD_NAME(name_literal) tracy::SetThreadName(name_literal)

#else

// A sizeof never runs its argument, and a value that exists only to be plotted still counts as used.
#define VKM_PLATFORM_ZONE(name_literal)        ((void)sizeof(name_literal))
#define VKM_PLATFORM_PLOT(name_literal, value) ((void)sizeof(name_literal), (void)sizeof(value))
#define VKM_PLATFORM_THREAD_NAME(name_literal) ((void)sizeof(name_literal))

#endif
