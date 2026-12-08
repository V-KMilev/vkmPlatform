#pragma once

#include <chrono>
#include <optional>

namespace Vkm::Platform {

/**
 * @brief A loop's frames held to a rate by sleeping until each is due: the loop's own, with a window or none.
 *
 * Paced from the last frame's deadline, so the loop's work comes out of the period; docs/how-it-works.md says why.
 */
class FramePacer {
    public:
        /// On Windows, ask for a 1 ms scheduler tick for the process while the pacer lives, as a sleep otherwise wakes on the 15.6 ms one: the host's own sleeps too.
        FramePacer();
        ~FramePacer();

        FramePacer(const FramePacer& other) = delete;
        FramePacer& operator=(const FramePacer& other) = delete;

        FramePacer(FramePacer && other) = delete;
        FramePacer& operator=(FramePacer && other) = delete;

    public:
        /// Hold the frames to @p rate a second, 0 or less running them as fast as they come; a change is logged.
        void setRate(int rate);

        /// End a frame: wait until the next is due at the rate; at once with none.
        void wait();

        /// The frames a second it holds to; 0 for none.
        int rate() const { return m_rate; }

    private:
        /// Sleep for @p span, on Windows on a high-resolution timer: docs/how-it-works.md, The frame pacer, says why.
        void sleepFor(std::chrono::steady_clock::duration span);

    private:
        int                                                  m_rate = 0;
        std::optional<std::chrono::steady_clock::time_point> m_deadline;  ///< The last frame's end, which the next is paced from.

#if defined(_WIN32)
        void* m_timer = nullptr;  ///< The high-resolution timer; null where Windows refuses one.
#endif
};

} // namespace Vkm::Platform
