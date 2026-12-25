#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>

namespace Vkm::Platform::Detail {

/**
 * @brief Learns what it costs a thread to share its work with the pool's sleeping workers.
 *
 * Each worker's wake holds back its share of the work, so the wakes count shared over the threads. The thread also waits for a wake of its own when a worker ends last, taken to be as long as the first worker's. Once what the loops kept on their caller since could have saved adds up to the cost, it is forgotten, and a hand-off costs what waking the workers takes the caller until the next one. When that one still keeps the heaviest of those loops, the next forgetting waits for twice as much. Any thread may call it.
 */
class HandOffClock {
    public:
        using Clock = std::chrono::steady_clock;

    public:
        HandOffClock()  = default;
        ~HandOffClock() = default;

        HandOffClock(const HandOffClock& other) = delete;
        HandOffClock& operator=(const HandOffClock& other) = delete;

        HandOffClock(HandOffClock && other) = delete;
        HandOffClock& operator=(HandOffClock && other) = delete;

    public:
        /// @param now When the caller starts to wake the workers.
        void begin(Clock::time_point now) {
            // The workers of the last hand-off are up by now, or as late as makes no difference.
            const Clock::rep woke = m_woke.exchange(0, std::memory_order_relaxed);
            if (woke != 0 && learned()) m_wakes.store(mean(m_wakes.load(std::memory_order_relaxed), woke), std::memory_order_relaxed);
            m_begun.store(now.time_since_epoch().count());
        }

        /// @param took How long waking the workers took the caller.
        void posted(Clock::duration took) {
            const Clock::rep before = m_post.load(std::memory_order_relaxed);
            m_post.store(before == 0 ? took.count() : mean(before, took.count()), std::memory_order_relaxed);
        }

        /// Marks the newest hand-off, so that a worker can tell whether one began while it slept.
        Clock::rep newest() const { return m_begun.load(); }

        /// @param now When the work of a hand-off is done.
        void end(Clock::time_point now) { m_ended.store(now.time_since_epoch().count(), std::memory_order_relaxed); }

        /**
         * @param now     When a worker that slept through the newest hand-off is up.
         * @param threads How many threads share the work, the caller among them.
         */
        void arrive(Clock::time_point now, size_t threads) {
            const Clock::rep at    = now.time_since_epoch().count();
            const Clock::rep begun = m_begun.load();
            const Clock::rep ended = m_ended.load(std::memory_order_relaxed);
            // A worker up after the work was done held back all of it, and no more.
            const Clock::rep took  = (ended > begun ? std::min(at, ended) : at) - begun;
            if (took <= 0 || m_woke.fetch_add(took, std::memory_order_relaxed) != 0) return;
            const bool knew = learned();
            m_first.store(knew ? mean(m_first.load(std::memory_order_relaxed), took) : took, std::memory_order_relaxed);
            if (!knew) m_wakes.store(took, std::memory_order_relaxed);
            if (m_forgotten.exchange(false, std::memory_order_relaxed)) {
                // A forgetting that found nothing to share waits twice as long the next time, as in binary exponential backoff (Metcalfe and Boggs 1976).
                const Clock::rep waits = m_waits.load(std::memory_order_relaxed);
                m_waits.store(m_heaviest.load(std::memory_order_relaxed) > cost(threads).count() ? 1 : 2 * waits, std::memory_order_relaxed);
            }
            m_heaviest.store(0, std::memory_order_relaxed);
            m_kept.store(0, std::memory_order_relaxed);
        }

        /**
         * @brief Count a loop that ran on its caller alone while it could have been shared.
         *
         * @param took    How long the loop ran.
         * @param threads How many threads would have shared it, the caller among them.
         */
        void keep(Clock::duration took, size_t threads) {
            // What the workers would have taken off the loop, and what sharing it could have saved at the least a hand-off costs.
            const Clock::rep taken = took.count() - took.count() / static_cast<Clock::rep>(threads);
            const Clock::rep saved = taken - m_post.load(std::memory_order_relaxed);
            if (taken > m_heaviest.load(std::memory_order_relaxed)) m_heaviest.store(taken, std::memory_order_relaxed);
            if (saved <= 0 || !learned() || m_forgotten.load(std::memory_order_relaxed)) return;
            const Clock::rep kept = m_kept.fetch_add(saved, std::memory_order_relaxed) + saved;
            if (kept >= cost(threads).count() * m_waits.load(std::memory_order_relaxed)) m_forgotten.store(true, std::memory_order_relaxed);
        }

        /**
         * @brief What the next hand-off will cost.
         *
         * @param threads How many threads share the work, the caller among them.
         * @return 0 before a worker was first up after a hand-off.
         */
        Clock::duration cost(size_t threads) const {
            if (!learned()) return Clock::duration::zero();
            if (m_forgotten.load(std::memory_order_relaxed)) return Clock::duration(m_post.load(std::memory_order_relaxed));
            const Clock::rep wakes = m_wakes.load(std::memory_order_relaxed) / static_cast<Clock::rep>(threads);
            return Clock::duration(m_first.load(std::memory_order_relaxed) + wakes);
        }

    private:
        bool learned() const { return m_first.load(std::memory_order_relaxed) != 0; }

        /// The mean of both, with what is new counted as twice what is known at most.
        static Clock::rep mean(Clock::rep known, Clock::rep took) { return (known + std::min(took, 2 * known)) / 2; }

    private:
        std::atomic<Clock::rep> m_begun{0};          ///< When the newest hand-off began.
        std::atomic<Clock::rep> m_ended{0};          ///< When the work of a hand-off was last done.
        std::atomic<Clock::rep> m_woke{0};           ///< The wakes of the workers up since the newest hand-off began, added up.
        std::atomic<Clock::rep> m_wakes{0};          ///< What the workers' wakes of a hand-off add up to.
        std::atomic<Clock::rep> m_first{0};          ///< How long the first worker of a hand-off takes to be up, or 0 before one was.
        std::atomic<Clock::rep> m_post{0};           ///< How long waking the workers takes the caller.
        std::atomic<Clock::rep> m_kept{0};           ///< What the loops kept on their caller since the last hand-off could have saved.
        std::atomic<Clock::rep> m_heaviest{0};       ///< What the workers would have taken off the heaviest of them.
        std::atomic<Clock::rep> m_waits{1};          ///< How many times the cost they must save before it is forgotten.
        std::atomic<bool>       m_forgotten{false};  ///< Whether the cost is forgotten until the next hand-off.
};

} // namespace Vkm::Platform::Detail
