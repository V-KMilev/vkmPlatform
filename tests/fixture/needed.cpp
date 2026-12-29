// The library that needing.cpp needs.

#if defined(_WIN32)
    #define VKM_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
    #define VKM_FIXTURE_EXPORT extern "C"
#endif

VKM_FIXTURE_EXPORT int vkmFixtureNeeded() { return 42; }
