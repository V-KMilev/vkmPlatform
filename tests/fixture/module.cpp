// A dynamic library for the suite to load: a symbol that answers, six that crash, one that has it crash as it is unloaded, and nothing of the platform.

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(_WIN32)
    #define VKM_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
    #define VKM_FIXTURE_EXPORT extern "C"
#endif

namespace {

volatile uintptr_t g_nowhere       = 0;                      ///< An address no page holds, which the compiler cannot see is one.
volatile uintptr_t g_wild          = 0xdead000000000000ull;  ///< An address x86-64 cannot name, refused before any page is asked for, as a wild pointer's is.
volatile uintptr_t g_stray         = 0x1000;                 ///< An address no page holds that is not null, as a dangling pointer's: neither system maps the first 64 KiB.
volatile int       g_calls         = 0;                      ///< Counted after a call to where no code is, so it is a call, not a jump: its return address is in the function that made it.
volatile int       g_deepest       = 1 << 30;                ///< A depth no stack reaches, so the recursion below has an end the compiler cannot see past.
volatile bool      g_crashAtUnload = false;                  ///< Whether the library crashes as it is unloaded.

} // namespace

VKM_FIXTURE_EXPORT int vkmFixtureAnswer() { return 42; }

VKM_FIXTURE_EXPORT void vkmFixtureCrash() { *reinterpret_cast<volatile int*>(g_nowhere) = 1; }

VKM_FIXTURE_EXPORT void vkmFixtureCrashWild() { *reinterpret_cast<volatile int*>(g_wild) = 1; }

VKM_FIXTURE_EXPORT void vkmFixtureCallNull() {
    reinterpret_cast<void (*)()>(g_nowhere)();
    g_calls = g_calls + 1;
}

VKM_FIXTURE_EXPORT void vkmFixtureCallStray() {
    reinterpret_cast<void (*)()>(g_stray)();
    g_calls = g_calls + 1;
}

VKM_FIXTURE_EXPORT void vkmFixtureCallData() {
    reinterpret_cast<void (*)()>(reinterpret_cast<uintptr_t>(&g_calls))();
    g_calls = g_calls + 1;
}

VKM_FIXTURE_EXPORT int vkmFixtureOverflow(int depth) {
    // A frame of its own each call, until the stack overflows.
    volatile char frame[256] = {};
    if (depth >= g_deepest) return frame[0];
    frame[depth % 256] = static_cast<char>(depth);
    return vkmFixtureOverflow(depth + 1) + frame[0];
}

VKM_FIXTURE_EXPORT void vkmFixtureCrashAtUnload() { g_crashAtUnload = true; }

namespace {

class AtUnload {
    public:
        AtUnload() = default;
        ~AtUnload() {
            if (!g_crashAtUnload) return;
            // A second on: meanwhile the system's loader holds its lock, which another thread's crash report waits on.
            std::this_thread::sleep_for(std::chrono::seconds(1));
            vkmFixtureCrash();
        }

        AtUnload(const AtUnload& other) = delete;
        AtUnload& operator=(const AtUnload& other) = delete;

        AtUnload(AtUnload && other) = delete;
        AtUnload& operator=(AtUnload && other) = delete;
};

AtUnload g_atUnload;  ///< Destroyed as the library is unloaded, with the loader's lock held.

} // namespace
