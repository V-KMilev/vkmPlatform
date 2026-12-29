// A library that loads only with another one, needed.cpp's.

#if defined(_WIN32)
    #define VKM_FIXTURE_EXPORT extern "C" __declspec(dllexport)
    #define VKM_FIXTURE_IMPORT extern "C" __declspec(dllimport)
#else
    #define VKM_FIXTURE_EXPORT extern "C"
    #define VKM_FIXTURE_IMPORT extern "C"
#endif

VKM_FIXTURE_IMPORT int vkmFixtureNeeded();

VKM_FIXTURE_EXPORT int vkmFixtureAnswer() { return vkmFixtureNeeded(); }
