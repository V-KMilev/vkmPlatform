#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <utility>

namespace Vkm::Platform::Detail {

/**
 * @brief Tells, while a loop runs on its caller, what its items cost, and so whether some of them outlast handing them to the pool.
 *
 * Each look covers more items than the last one. An item is taken to cost what the additional ones took, because the rest of the time may be the look's own or a cold cache's. A look that took as long as a hand-off counts whole.
 */
class LoopPace {
    public:
        using Clock = std::chrono::steady_clock;

    public:
        /// @param begun When the loop's first item starts.
        explicit LoopPace(Clock::time_point begun) : m_at(begun) {}
        ~LoopPace() = default;

        LoopPace(const LoopPace& other) = default;
        LoopPace& operator=(const LoopPace& other) = default;

        LoopPace(LoopPace && other) = default;
        LoopPace& operator=(LoopPace && other) = default;

    public:
        /**
         * @brief Look at the loop.
         *
         * @param now     The time of the look.
         * @param ran     How many items ran since the last look, more than there were then.
         * @param items   How many items could be handed over.
         * @param handOff What a hand-off costs.
         * @return Whether @p items items take longer than @p handOff.
         */
        bool outlasts(Clock::time_point now, size_t ran, size_t items, Clock::duration handOff) {
            const Clock::duration took = now - std::exchange(m_at, now);
            const Clock::duration more = took - std::exchange(m_took, took);
            const size_t before        = std::exchange(m_ran, ran);
            if (took >= handOff)  m_item = mean(took, ran);
            else if (before == 0) m_item = 0;  // The first look has none to compare with.
            else                  m_item = std::max(0.0, mean(more, ran - before));
            return m_item * static_cast<double>(items) > static_cast<double>(handOff.count());
        }

        /**
         * @brief How many items run within @p span, at least 1.
         *
         * Only after outlasts() said yes.
         */
        size_t within(Clock::duration span) const {
            const auto ticks = static_cast<double>(span.count());
            return ticks <= m_item ? 1 : static_cast<size_t>(ticks / m_item);
        }

    private:
        static double mean(Clock::duration took, size_t items) {
            return static_cast<double>(took.count()) / static_cast<double>(items);
        }

    private:
        Clock::time_point m_at;        ///< When the last look was.
        Clock::duration   m_took{0};   ///< How long the last look's items took.
        size_t            m_ran  = 0;  ///< How many items the last look covered.
        double            m_item = 0;  ///< What an item is taken to cost, in the clock's ticks.
};

/**
 * @brief Cuts a loop into pieces that shrink toward its end, so that no thread is left alone with a long one.
 *
 * Each round of pieces, one for each thread, takes half of what is left, for as long as that makes no piece too short.
 */
class Pieces {
    public:
        /**
         * @brief Cut a loop.
         *
         * @param items    How many items the loop has, at least 1.
         * @param threads  How many threads share it, at least 1.
         * @param shortest How many items a piece has at least, 1 or more. The last one may have fewer.
         */
        Pieces(size_t items, size_t threads, size_t shortest) : m_items(items), m_threads(threads), m_shortest(shortest) {
            while ((m_items >> (m_rounds + 1)) / m_threads >= m_shortest) ++m_rounds;
            m_last = m_items >> m_rounds;
        }
        ~Pieces() = default;

        Pieces(const Pieces& other) = default;
        Pieces& operator=(const Pieces& other) = default;

        Pieces(Pieces && other) = default;
        Pieces& operator=(Pieces && other) = default;

    public:
        size_t count() const { return m_rounds * m_threads + (m_last + m_shortest - 1) / m_shortest; }

        /// The first item of @p piece and the one past its last.
        std::pair<size_t, size_t> operator[](size_t piece) const {
            const size_t round = piece / m_threads;
            if (round >= m_rounds) {
                const size_t first = m_items - m_last + (piece - m_rounds * m_threads) * m_shortest;
                return {first, std::min(m_items, first + m_shortest)};
            }
            const size_t left  = m_items >> round;
            const size_t taken = left - left / 2;
            const size_t from  = m_items - left;
            const size_t place = piece % m_threads;
            return {from + taken * place / m_threads, from + taken * (place + 1) / m_threads};
        }

    private:
        size_t m_items;
        size_t m_threads;
        size_t m_shortest;
        size_t m_rounds = 0;  ///< How many rounds take half of what is left.
        size_t m_last   = 0;  ///< How many items the rounds leave, for pieces of m_shortest.
};

} // namespace Vkm::Platform::Detail
