#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <future>
#include <utility>

namespace Vkm::Platform {

namespace Detail {
/// The process's thread pool.
class Pool;
}

/**
 * @brief A task that runs once for each index of a range, queued on the pool as one entry.
 *
 * The batch borrows its task and allocates nothing. The batch and its task must outlive the matching waitForBatch(); after that the batch can be queued again.
 */
class Batch {
    public:
        /**
         * @brief Make a batch that calls @p task once per index.
         *
         * @tparam Fn Callable taking a size_t index.
         * @param task Borrowed and not copied. It runs on whichever thread claims the index: a worker, the waiter or a caller of runQueued().
         */
        template<typename Fn>
        explicit Batch(const Fn& task)
            : m_run([](const void* body, size_t index) { (*static_cast<const Fn*>(body))(index); })
            , m_task(&task)
        {}

        /// Refused, because a temporary task is gone before a worker reaches it.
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
        size_t      m_count = 0;  ///< How many indices the queued run has, or 0 once it has been waited for.
        size_t      m_slot  = 0;  ///< The pool's slot it is queued in. The slot count means none: its waiter then runs it alone.
};

namespace Detail {

/// The pool's side of addTask(), with the task wrapped as one type.
void addTask(std::packaged_task<void()> && task);

/// Wait for @p batch when parallelFor's own chunk has thrown: that throw is the one rethrown, so a throw of the batch's is logged.
void waitForBatchAfterThrow(Batch& batch);

} // namespace Detail

/**
 * @brief Run @p task once on the pool, with nobody waiting for it.
 *
 * It runs on one of the pool's threads, or on a thread that calls runQueued(). Where the system started no thread, it runs on its caller before addTask() returns, so it may wait neither for its caller nor for a lock that its caller holds. Queuing it takes no lock. After shutdownPool() it is dropped with a warning.
 *
 * A move-only task is accepted. A std::packaged_task keeps its result and its throw in its own future; any other throw is logged by the thread that ran the task.
 *
 * @tparam Fn Callable taking nothing.
 */
template<typename Fn>
void addTask(Fn&& task) {
    Detail::addTask(std::packaged_task<void()>([run = std::forward<Fn>(task)]() mutable { run(); }));
}

/**
 * @brief Queue indices [0, @p count) of @p batch as one entry, and wake the workers. Queuing takes no lock.
 *
 * No worker takes part, and waitForBatch() runs every index itself, in order, when the batch was queued from a worker, in a pool without workers or after shutdownPool(), or when the pool had no slot for it, which is logged. The pool has 64 slots of at most 2^31 - 1 indices each.
 *
 * @param batch If it was queued before, it must have been waited for since.
 * @param count How many indices; 0 queues nothing.
 */
void addBatch(Batch& batch, size_t count);

/**
 * @brief Run the indices of @p batch that no worker has claimed, then wait until every index has finished.
 *
 * An index that throws still counts as finished. The throw of the lowest index is rethrown here, whichever thread threw first, and any other is logged.
 */
void waitForBatch(Batch& batch);

/**
 * @brief Run one piece of the pool's queued work on the calling thread: an index of a queued batch, or else the oldest task.
 *
 * It is for a thread that waits on the pool's work. Never call it on a frame's thread, because a task runs for as long as it takes.
 *
 * @return Whether it ran something.
 */
bool runQueued();

/**
 * @brief How many logical CPUs the process may run on, at least 1.
 *
 * Each of a core's SMT siblings counts. The process's affinity decides which CPUs count; on Linux that is the main thread's affinity.
 */
size_t logicalCpuCount();

/**
 * @brief Make the pool with @p workers beside the caller instead of the default, which is one fewer than the physical cores, and at least one.
 *
 * A process that has the machine to itself keeps every CPU busy with `startPool(logicalCpuCount() - 1)`, because the caller runs a share too.
 *
 * Call it before the pool's first use. Calling it once the pool is made, or after shutdownPool(), is the caller's error.
 *
 * @param workers 0 makes the pool without workers: every loop and batch runs on its caller, in order, and the tasks on one thread kept for them. A run on workers can be compared with that one.
 */
void startPool(size_t workers);

/**
 * @brief Stop the pool: let the workers finish what they are running, join them, and drop the tasks still queued.
 *
 * Call it before main returns. Otherwise the pool would end after the objects its tasks write into are gone, and on Windows its join would hang.
 *
 * Afterwards parallelFor and batches run on their caller. A second call does nothing. Calling it from one of the pool's own threads is the caller's error.
 */
void shutdownPool();

/// Whether the calling thread is one of the pool's own, on which parallelFor and a batch run serially.
bool isWorkerThread();

/**
 * @brief How many workers share the caller's loops: none in the pool without workers, or once shutdownPool() has begun.
 *
 * The call makes the pool when nothing has used it yet, so startPool() must come before. The count is of the workers the system managed to start.
 */
size_t workerCount();

/**
 * @brief Call @p function for each index in [0, @p count), in chunks of @p grain indices spread over the pool.
 *
 * The caller runs the first chunk. Called from a worker it runs serially. It returns once every chunk has run; the throw of the lowest chunk that threw is then rethrown, and any other is logged.
 *
 * @tparam Function Callable taking a size_t index.
 * @param count    How many indices.
 * @param grain    How many indices a chunk has; 0 is taken as 1.
 * @param function Called once per index, on the thread that runs its chunk.
 */
template<class Function>
void parallelFor(size_t count, size_t grain, Function&& function) {
    if (count == 0) return;

    grain = std::max<size_t>(grain, 1);

    // Chunk 0 is the caller's. Index i of the batch is chunk i + 1.
    const size_t chunks = (count - 1) / grain + 1;
    const auto runChunk = [&](size_t chunk) {
        const size_t end = std::min(count, (chunk + 1) * grain);
        for (size_t index = chunk * grain; index < end; ++index) function(index);
    };
    const auto runBatchIndex = [&](size_t index) { runChunk(index + 1); };
    Batch batch(runBatchIndex);

    addBatch(batch, chunks - 1);

    // The queued chunks use this frame's locals, so wait for them before the throw leaves it.
    try {
        runChunk(0);
    } catch (...) {
        Detail::waitForBatchAfterThrow(batch);
        throw;
    }
    waitForBatch(batch);
}

namespace Detail {

/// Runs the items [first, end) of a loop whose function is @p body.
using RunItems = void (*)(void* body, size_t first, size_t end);

/// The pool's side of parallelFor(count, function), with the function's type erased.
void shareLoop(size_t count, void* body, RunItems run);

/// What handing a loop to the pool costs now (HandOffClock::cost()).
std::chrono::steady_clock::duration handOffCost();

/// How many sleeping workers the next batch wakes.
size_t sleepingWorkers();

} // namespace Detail

/**
 * @brief Call @p function for each index in [0, @p count), and share the loop with the pool once that is worth it.
 *
 * The caller starts alone and times what it runs. When what is left outlasts waking a worker, it is spread over the pool in pieces that shrink toward the end. Called from a worker it runs serially. It returns once every piece has run; a throw ends its piece alone, and the throw of the lowest index is rethrown, as in waitForBatch().
 *
 * @tparam Function Callable taking a size_t index.
 * @param count    How many indices.
 * @param function Called once per index, on the caller or on a worker.
 */
template<class Function>
void parallelFor(size_t count, Function&& function) {
    auto run = [&function](size_t first, size_t end) {
        for (size_t index = first; index < end; ++index) function(index);
    };
    Detail::shareLoop(count, &run, [](void* body, size_t first, size_t end) { (*static_cast<decltype(run)*>(body))(first, end); });
}

} // namespace Vkm::Platform
