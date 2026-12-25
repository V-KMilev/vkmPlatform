// GCC for Windows allocates each thread_local object for its thread, and frees that memory as the thread ends. Only after that does the C runtime destroy the object, in memory that the heap may have written over. This file defines the function that registers such an object. The linker then does not take the C runtime's, and a thread's objects are destroyed before their memory goes (docs/how-it-works.md, "Threads").

#if defined(__MINGW32__) && !defined(__clang__)

#include <cstdlib>

#include <pthread.h>

#include "vkm_platform/windows_api.h"

namespace {

struct Registered {
    void      (*destroy)(void*);
    void*       object;
    HMODULE     library;  ///< The program or library that `destroy` is in. It stays loaded until the object is destroyed, as on Linux.
    Registered* before;   ///< The one that the thread registered before this one.
};

pthread_key_t g_newest = 0;  ///< Each thread's newest object.

Registered* newest() {
    return static_cast<Registered*>(pthread_getspecific(g_newest));
}

void destroyAll(void* first) {
    // A destructor may register one more object, which is then the next.
    for (auto* each = static_cast<Registered*>(first); each; each = newest()) {
        pthread_setspecific(g_newest, each->before);
        each->destroy(each->object);
        ::FreeLibrary(each->library);
        delete each;
    }
}

// As a thread ends, the thread library calls its keys' destructors, from the newest key to the oldest. The compiler's key, whose destructor frees the objects' memory, is older than this one, because an object is allocated before it is registered.
int makeKey() {
    // No key's destructor is called as the program ends, so the thread that ends it destroys its objects here.
    std::atexit([] { destroyAll(newest()); });
    return pthread_key_create(&g_newest, destroyAll);
}

} // namespace

extern "C" int __cxa_thread_atexit(void (*destroy)(void*), void* object, void*) noexcept {
    static const int s_failed = makeKey();
    if (s_failed) return s_failed;

    HMODULE library = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(destroy), &library);
    return pthread_setspecific(g_newest, new Registered{destroy, object, library, newest()});
}

#endif
