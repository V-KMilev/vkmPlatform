#pragma once

#include <algorithm>
#include <cstddef>
#include <future>
#include <utility>

namespace Vkm::Platform {

namespace Detail {
/// The process's workers, the batches in its slots and the tasks queued behind them.
class Pool;
}

/**
 * @brief A run of tasks addressed by index, queued on the pool as one entry.
 *
 * The task is borrowed, not copied, so a batch of any size allocates nothing, made on the stack or kept as a member. The batch and its task must outlive the matching waitForBatch(); once waited for, it may be queued again. Its indices are claimed from a slot of the pool's while it is queued, never from the batch: a worker that comes late touches nothing of the caller's.
 */
class Batch {
    public:
        /**
         * @brief A batch whose every index is a call of @p task; addBatch says how many.
         *
         * @tparam Fn Callable taking a size_t index.
         * @param task Called once per index, on the thread that claims it: a worker, the waiter or a caller of runQueued(); borrowed, not copied.
         */
        template<typename Fn>
        explicit Batch(const Fn& task)
            : m_run([](const void* body, size_t index) { (*static_cast<const Fn*>(body))(index); })
            , m_task(&task)
        {}

        /// Refused: a temporary task is gone before a worker reaches it.
        template<typename Fn>
        explicit Batch(const Fn && task) = delete;

        ~Batch() = default;

        Batch(const Batch& other) = delete;
        Batch& operator=(const Batch& other) = delete;

        Batch(Batch && other) = delete;
        Batch& operator=(Batch && other) = delete;

    private:
        friend class Detail::Pool;

        using Run = void (*)(const void* task, size_t index);

    private:
        Run         m_run   = nullptr;
        const void* m_task  = nullptr;
        size_t      m_count = 0;  ///< Indices of the run queued, until it is waited for.
        size_t      m_slot  = 0;  ///< The pool's slot it is queued in, or the slot count for none, when its waiter runs it alone.
};

namespace Detail {

/// The pool's side of addTask(), the task wrapped as one type.
void addTask(std::packaged_task<void()> && task);

/// waitForBatch for parallelFor once its caller's own chunk threw, which it rethrows: a throw of the batch's is logged.
void waitForBatchAfterThrow(Batch& batch);

} // namespace Detail

/**
 * @brief Run @p task once on the pool, with nobody waiting on it: on a worker, or on a thread calling runQueued().
 *
 * Handed in without a lock, so it never waits on another thread. Move-only tasks are taken too, a std::packaged_task among them, whose future then says how it went. Any other throw is caught and logged by the thread that ran it. Refused with a warning after shutdownPool(), when nothing drains the queue.
 *
 * @tparam Fn Callable taking nothing.
 */
template<typename Fn>
void addTask(Fn&& task) {
    Detail::addTask(std::packaged_task<void()>([run = std::forward<Fn>(task)]() mutable { run(); }));
}

/**
 * @brief Queue indices [0, @p count) of @p batch as one entry, and wake the workers; it takes no lock, so it never waits on another thread.
 *
 * waitForBatch() runs every index itself, in order, of a batch queued from a worker or after shutdownPool(), and of one the pool has no slot for, which is said: more batches queued at once than its 64 slots, or more indices than a slot counts, 2^31 - 1.
 *
 * @param batch The batch, whose run queued last must have been waited for.
 * @param count How many indices; none queues nothing.
 */
void addBatch(Batch& batch, size_t count);

/**
 * @brief Run every index of @p batch no worker has claimed, then wait until every index has retired.
 *
 * It waits on nothing but the indices other threads are running. An index that throws still retires; the lowest index's throw is rethrown here, whichever thread threw first, and any other is logged.
 */
void waitForBatch(Batch& batch);

/**
 * @brief Run one piece of what the pool has queued on the calling thread: an index of a queued batch, else the oldest task.
 *
 * For a thread that waits on what the pool runs, so that it works beside the workers rather than sleep, as a tool's main thread awaiting its loads. A task runs for as long as it takes, so never on a frame's thread.
 *
 * @return Whether it ran one; false when nothing is queued.
 */
bool runQueued();

/// The logical CPUs the process may run on, each of a core's SMT siblings counted, by the affinity the pool's default counts its cores by (on Linux, the main thread's); one at least.
size_t logicalCpuCount();

/**
 * @brief Make the pool with @p workers beside the caller, one at least, where its first use would make it one fewer than the physical cores.
 *
 * For a process that is one batch of work and has the machine to itself, as a tool's is: logicalCpuCount() - 1 has every CPU work, the caller's share among them. A game or an editor keeps the default, which leaves room to its own threads that draw and play. Called before the pool's first use; once the pool is made, or after shutdownPool(), a call is a caller's error.
 */
void startPool(size_t workers);

/**
 * @brief Join the workers: started work finishes, a worker still at it two seconds on said once, and queued tasks are dropped; parallelFor and a batch run on their caller from then on.
 *
 * Called before main returns, as the pool's own end comes after whatever its tasks write into, and on Windows inside a library's unload, where a join hangs. A pool never used starts no worker for it, and one first used after it has none; a second call does nothing; a call from a pool's own thread, which would wait for itself, is a caller's error.
 */
void shutdownPool();

/// Whether the calling thread is one of the pool's, on which a batch, and so parallelFor, runs serially.
bool isWorkerThread();

/// The workers beside the caller, made by startPool() or on first use, as many as the system started; none once shutdownPool() has begun.
size_t workerCount();

/**
 * @brief Run @p function over [0, count) in @p grain-sized chunks across the pool, the caller running the first.
 *
 * Serial on a worker, as a batch is. Returns once every chunk has run, then rethrows the throw of the lowest chunk that threw, the caller's first; any other is logged.
 *
 * @tparam Function Callable taking a size_t index.
 * @param count    Indices, counted from 0.
 * @param grain    Indices a chunk; 0 is taken as 1.
 * @param function Called once per index, on whichever thread runs its chunk.
 */
template<class Function>
void parallelFor(size_t count, size_t grain, Function&& function) {
    if (count == 0) return;

    grain = std::max<size_t>(grain, 1);

    // Chunk 0 is the caller's; batch index i is chunk i + 1.
    const size_t chunks = (count - 1) / grain + 1;
    const auto runChunk = [&](size_t chunk) {
        const size_t end = std::min(count, (chunk + 1) * grain);
        for (size_t index = chunk * grain; index < end; ++index) function(index);
    };
    const auto runBatchIndex = [&](size_t index) { runChunk(index + 1); };
    Batch batch(runBatchIndex);

    addBatch(batch, chunks - 1);

    // Queued indices reach into this frame, so join before the caller's throw leaves it.
    try {
        runChunk(0);
    } catch (...) {
        Detail::waitForBatchAfterThrow(batch);
        throw;
    }
    waitForBatch(batch);
}

/**
 * @brief The grain parallelFor splits @p count items by once it splits them: CHUNKS_PER_THREAD chunks for each worker and the caller.
 *
 * For a caller that decides by its own measure of the work whether to split at all.
 *
 * @return Items a chunk, one at least.
 */
inline size_t parallelGrain(size_t count) {
    constexpr size_t CHUNKS_PER_THREAD = 8;
    return std::max<size_t>(count / ((workerCount() + 1) * CHUNKS_PER_THREAD), 1);
}

/// parallelFor by parallelGrain's grain, or on the caller below MIN_PARALLEL items.
template<class Function>
void parallelFor(size_t count, Function&& function) {
    // Below this, the dispatch (waking the workers, waiting on them) outweighs light work, so a grain of count runs it all on the caller; a caller whose items are heavy gives its own grain.
    constexpr size_t MIN_PARALLEL = 2048;

    parallelFor(count, count < MIN_PARALLEL ? count : parallelGrain(count), function);
}

} // namespace Vkm::Platform
