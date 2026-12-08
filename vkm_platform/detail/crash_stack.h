#pragma once

#include <memory>

namespace Vkm::Platform {

/**
 * @brief Keeps room on the calling thread to report its own stack overflow.
 *
 * On Linux this is an alternate signal stack. When the object goes, the thread gets back the one it had before. On Windows the thread keeps the room for the rest of its life. A thread that cannot have the room is logged.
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
        /// The alternate stack, and the one the thread had before it.
        struct Kept;

    private:
        std::unique_ptr<Kept> m_kept;  ///< Null on Windows, and where Linux refused the stack.
};

} // namespace Vkm::Platform
