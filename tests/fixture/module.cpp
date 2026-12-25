// A dynamic library for the suite to load. It exports one function that returns a number, six that crash, one that makes the library crash when it is unloaded, and one that gives the calling thread an object of its own.

#include <cstdint>

#if defined(_WIN32)
    #define VKM_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
    #define VKM_FIXTURE_EXPORT extern "C"
#endif

namespace {

volatile uintptr_t g_nowhere = 0;                      ///< A null address, volatile so that the compiler cannot see that.
volatile uintptr_t g_wild    = 0xdead000000000000ull;  ///< An address that x86-64 cannot name, like a wild pointer's. The processor refuses it before it looks for a page.
volatile uintptr_t g_stray   = 0x1000;                 ///< Not null, but no page holds it: neither system maps the first 64 KiB.
volatile int       g_calls   = 0;                      ///< Counted up after each call to a place with no code, which keeps it a call and not a jump.
volatile int       g_deepest = 1 << 30;                ///< A depth no stack reaches, which the compiler cannot see.

void (*volatile g_meanwhile)() = nullptr;  ///< What the unload calls before it crashes, or null when it does not.

struct Own {
    ~Own() { g_calls = g_calls + 1; }
};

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
    // Each call has a frame of its own, until the stack overflows.
    volatile char frame[256] = {};
    if (depth >= g_deepest) return frame[0];
    frame[depth % 256] = static_cast<char>(depth);
    return vkmFixtureOverflow(depth + 1) + frame[0];
}

VKM_FIXTURE_EXPORT void vkmFixtureCrashAtUnload(void (*meanwhile)()) { g_meanwhile = meanwhile; }

VKM_FIXTURE_EXPORT void vkmFixtureOwnObject() { thread_local const Own t_own; }

namespace {

class AtUnload {
    public:
        AtUnload() = default;
        ~AtUnload() {
            if (!g_meanwhile) return;
            g_meanwhile();
            vkmFixtureCrash();
        }

        AtUnload(const AtUnload& other) = delete;
        AtUnload& operator=(const AtUnload& other) = delete;

        AtUnload(AtUnload && other) = delete;
        AtUnload& operator=(AtUnload && other) = delete;
};

AtUnload g_atUnload;  ///< Destroyed when the library is unloaded, while the loader holds its lock.

} // namespace
