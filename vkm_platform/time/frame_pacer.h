#pragma once

#include <chrono>
#include <optional>

namespace Vkm::Platform {

namespace Detail {

/// The deadlines of a loop's frames, worked out from given times alone.
class FramePace {
    public:
        FramePace()  = default;
        ~FramePace() = default;

        FramePace(const FramePace& other) = default;
        FramePace& operator=(const FramePace& other) = default;

        FramePace(FramePace && other) = default;
        FramePace& operator=(FramePace && other) = default;

    public:
        /**
         * @brief When the frame that ended at @p now is due to end.
         *
         * @param now    Not before the last call's.
         * @param period The time of one frame.
         * @return One period after the last deadline, or @p now for the first frame and for one that ran past that.
         */
        std::chrono::steady_clock::time_point next(
            std::chrono::steady_clock::time_point now,
            std::chrono::steady_clock::duration period
        );

    private:
        std::optional<std::chrono::steady_clock::time_point> m_deadline;  ///< The last one given.
};

} // namespace Detail

/**
 * @brief Holds a loop's frames to a rate by sleeping until each frame is due.
 *
 * Each deadline follows from the last one, so the loop's own work comes out of the period.
 */
class FramePacer {
    public:
        /**
         * @brief Set up the sleep timer.
         *
         * On Windows this asks for a 1 ms scheduler tick for the whole process while the pacer lives, so the program's other sleeps wake on it too.
         */
        FramePacer();
        ~FramePacer();

        FramePacer(const FramePacer& other) = delete;
        FramePacer& operator=(const FramePacer& other) = delete;

        FramePacer(FramePacer && other) = delete;
        FramePacer& operator=(FramePacer && other) = delete;

    public:
        /**
         * @brief Hold the frames to @p rate a second.
         *
         * A rate of 0 or less runs them as fast as they come.
         */
        void setRate(int rate);

        /// End a frame by waiting until the next one is due, or return at once when no rate is set.
        void wait();

        /**
         * @brief Sleep until the steady clock reads @p end, and never return before it does.
         *
         * The last millisecond is spun. A time already past returns at once. wait() still counts from the last frame's deadline.
         */
        void sleepUntil(std::chrono::steady_clock::time_point end);

        /// The rate frames are held to, in frames a second, or 0 for none.
        int rate() const { return m_rate; }

    private:
        /// Sleep for @p span, on Windows by a high-resolution timer (docs/how-it-works.md, "The frame pacer").
        void sleepFor(std::chrono::steady_clock::duration span);

    private:
        int               m_rate = 0;
        Detail::FramePace m_pace;

#if defined(_WIN32)
        void* m_timer = nullptr;  ///< Null where Windows refuses one.
#endif
};

} // namespace Vkm::Platform
