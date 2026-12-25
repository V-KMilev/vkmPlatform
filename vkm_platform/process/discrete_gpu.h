#pragma once

/**
 * @brief Asks an NVIDIA or AMD driver for the discrete GPU of a laptop that has two.
 *
 * Write it once, at file scope, in the main.cpp of each executable that draws: the drivers do not look in libraries. On Linux the macro is empty, and the environment decides (`__NV_PRIME_RENDER_OFFLOAD`, `DRI_PRIME`).
 */
#if defined(_WIN32)
#define VKM_PLATFORM_PREFER_DISCRETE_GPU()                                \
    extern "C" {                                                          \
    __declspec(dllexport) unsigned long NvOptimusEnablement = 1;          \
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;   \
    }
#else
#define VKM_PLATFORM_PREFER_DISCRETE_GPU()
#endif
