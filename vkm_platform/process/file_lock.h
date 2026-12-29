#pragma once

#include <cstdint>
#include <filesystem>

namespace Vkm::Platform {

/**
 * @brief An exclusive claim on a file, held for as long as the object lives.
 *
 * A second claim on the same file, from this process or another, is refused at once, or waits with wait(). The claim stops only another FileLock, never a read or a write. The system releases it when the process ends in any way, so a crash leaves none behind. A child process does not inherit it.
 */
class FileLock {
    public:
        /**
         * @brief Create @p path if it is missing, and claim it unless someone else holds it.
         *
         * @param path Its folder must exist. A file that cannot be opened is logged, and so is a claim that fails for any reason other than someone else's claim.
         */
        explicit FileLock(const std::filesystem::path& path);
        ~FileLock();

        FileLock(const FileLock& other) = delete;
        FileLock& operator=(const FileLock& other) = delete;

        FileLock(FileLock && other) noexcept;
        FileLock& operator=(FileLock && other) noexcept;

    public:
        /**
         * @brief Claim @p path as the constructor does, but while someone else holds it, wait until they let go.
         *
         * It says once in the log that it waits. A thread that holds the claim and waits for it again waits for good.
         *
         * @param path Its folder must exist.
         * @return The claim. It is not held after a failure, which is logged as the constructor logs one.
         */
        static FileLock wait(const std::filesystem::path& path);

        /**
         * @brief Whether this object holds the claim.
         */
        bool held() const { return m_handle != INVALID; }

        /**
         * @brief Whether the claim was refused because someone else holds the file.
         *
         * False when it failed for any other reason, such as a file system that takes no locks: nobody can say then whether the file is in use.
         */
        bool heldElsewhere() const { return m_heldElsewhere; }

    private:
        static constexpr intptr_t INVALID = -1;  ///< Both a bad descriptor and Windows' INVALID_HANDLE_VALUE are -1.

    private:
        FileLock(const std::filesystem::path& path, bool waits);

        /// Release the claim and close the file.
        void release() noexcept;

    private:
        intptr_t m_handle        = INVALID;  ///< A descriptor on Linux, a HANDLE on Windows.
        bool     m_heldElsewhere = false;
};

} // namespace Vkm::Platform
