#pragma once

#include <memory>

namespace Vkm::Platform {

/**
 * @brief Room on the calling thread for a crash's report of its own stack overflowing: on Linux an alternate signal stack while this lives, the one the thread had put back at the end; on Windows the stack's guarantee, for the thread's life.
 *
 * A thread that cannot have it is logged.
 */
class CrashStack {
    public:
        CrashStack();
        ~CrashStack();

        CrashStack(const CrashStack& other) = delete;
        CrashStack& operator=(const CrashStack& other) = delete;

        CrashStack(CrashStack && other) = delete;
        CrashStack& operator=(CrashStack && other) = delete;

    private:
        /// The stack kept, and the one the thread had before it.
        struct Kept;

    private:
        std::unique_ptr<Kept> m_kept;  ///< None on Windows, and where Linux refused the stack.
};

} // namespace Vkm::Platform
