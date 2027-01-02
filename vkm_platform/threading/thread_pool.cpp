#define VKM_LOG_CATEGORY "THREAD"

#include "vkm_platform/threading/thread_pool.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
    #include <linux/futex.h>
    #include <sched.h>
    #include <sys/syscall.h>
    #include <unistd.h>
#endif

#include "vkm_log/assert.h"
#include "vkm_log/logger.h"

#include "vkm_platform/detail/crash_stack.h"
#include "vkm_platform/detail/hand_off_clock.h"
#include "vkm_platform/detail/loop_split.h"
#include "vkm_platform/detail/profile.h"
#include "vkm_platform/windows_api.h"

namespace Vkm::Platform {

namespace {

thread_local bool t_isWorker = false;

constexpr size_t CACHE_LINE = std::hardware_destructive_interference_size;

#if defined(_WIN32)
DWORD_PTR narrowedAffinity() {
    DWORD_PTR allowed = 0;
    DWORD_PTR system  = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system) == 0 || allowed == system) return 0;
    return allowed;
}
#elif defined(__linux__)
bool processAffinity(cpu_set_t& allowed) {
    CPU_ZERO(&allowed);
    // The main thread's affinity, which taskset sets for a process, so the answer is the same on every thread.
    return sched_getaffinity(getpid(), sizeof(allowed), &allowed) == 0;
}
#endif

size_t physicalCores() {
    size_t cores = 0;
#if defined(_WIN32)
    // One record per core, each as long as its Size says. A process whose affinity was narrowed runs in one processor group, so only that group's cores in the mask count. Windows 10 keeps every process in one group, so there the count is too high beyond 64 logical CPUs.
    using Record = SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX;
    const DWORD_PTR allowed = narrowedAffinity();
    GROUP_AFFINITY own = {};
    const bool oneGroup = allowed != 0 && GetThreadGroupAffinity(GetCurrentThread(), &own) != 0;

    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    std::vector<char> records(bytes);
    auto* first = reinterpret_cast<Record*>(records.data());
    if (bytes == 0 || !GetLogicalProcessorInformationEx(RelationProcessorCore, first, &bytes)) return 0;
    for (DWORD at = 0; at < bytes; at += reinterpret_cast<const Record*>(&records[at])->Size) {
        const GROUP_AFFINITY& group = reinterpret_cast<const Record*>(&records[at])->Processor.GroupMask[0];
        if (!oneGroup || (group.Group == own.Group && (group.Mask & allowed) != 0)) ++cores;
    }
#elif defined(__linux__)
    // A core is the set of logical CPUs that share it, and each of them lists the set. core_id would not do: on some processors two cores with different ids share one front end.
    cpu_set_t allowed;
    const bool masked = processAffinity(allowed);
    std::set<std::string> siblingSets;
    std::error_code error;
    for (const auto& cpu : std::filesystem::directory_iterator("/sys/devices/system/cpu", error)) {
        // The folder also holds cpufreq and cpuidle.
        const std::string name = cpu.path().filename().string();
        const bool numbered    = name.size() > 3 && std::isdigit(static_cast<unsigned char>(name[3]));
        if (name.compare(0, 3, "cpu") != 0 || !numbered) continue;
        const int index = std::atoi(name.c_str() + 3);
        if (masked && (index >= CPU_SETSIZE || !CPU_ISSET(index, &allowed))) continue;
        std::ifstream file(cpu.path() / "topology" / "thread_siblings_list");
        std::string   siblings;
        if (std::getline(file, siblings)) siblingSets.insert(siblings);
    }
    cores = siblingSets.size();
#endif
    return cores;
}

enum class Wake {
    One,
    All
};

static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t), "the system sleeps on the word itself");

void waitWhile(std::atomic<uint32_t>& word, uint32_t value) {
    // This may return although nothing changed, so a caller reads the word again.
#if defined(_WIN32)
    WaitOnAddress(&word, &value, sizeof(value), INFINITE);
#elif defined(__linux__)
    syscall(SYS_futex, &word, FUTEX_WAIT_PRIVATE, value, nullptr, nullptr, 0);
#endif
}

void wake(std::atomic<uint32_t>& word, Wake reach) {
#if defined(_WIN32)
    if (reach == Wake::All) WakeByAddressAll(&word);
    else                    WakeByAddressSingle(&word);
#elif defined(__linux__)
    syscall(SYS_futex, &word, FUTEX_WAKE_PRIVATE, reach == Wake::All ? INT_MAX : 1, nullptr, nullptr, 0);
#endif
}

void logUnrethrown(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        LOG_ERROR("A batch index threw, and nobody rethrows it: %s", e.what());
    } catch (...) {
        LOG_ERROR("A batch index threw something no std::exception, and nobody rethrows it");
    }
}

} // namespace

namespace Detail {

class Pool {
    public:
        enum class Loops {
            Shared,    ///< The pool's threads and the caller.
            OnCaller,  ///< The caller alone, in order. The pool's threads run tasks only.
        };

        Pool(size_t threads, Loops loops);
        ~Pool() = delete;

        Pool(const Pool& other) = delete;
        Pool& operator=(const Pool& other) = delete;

        Pool(Pool && other) = delete;
        Pool& operator=(Pool && other) = delete;

    public:
        void addTask(std::packaged_task<void()> && task);
        void addBatch(Batch& batch, size_t count);
        void waitForBatch(Batch& batch);
        bool runQueued();
        void shutdown();

        size_t workerCount() const { return m_running && m_loops == Loops::Shared ? m_workers.size() : 0; }
        size_t sleepingWorkers() const { return m_loops == Loops::Shared ? m_sleeping.load() : 0; }
        HandOffClock::Clock::duration handOffCost() const { return m_handOff.cost(m_workers.size() + 1); }
        void keep(HandOffClock::Clock::duration took) { m_handOff.keep(took, m_workers.size() + 1); }

    private:
        // Cache lines of its own, so that threads working in two slots do not take a line from each other.
        struct alignas(CACHE_LINE) Slot {
            std::atomic<uint64_t> claims{0};    ///< The run's index count in the high half and the next index to claim in the low half, in one word so that a claim always reads the count of its own run.
            std::atomic<uint32_t> pending{0};   ///< How many indices have not finished, with WAITING set while the waiter sleeps on it.
            Batch::Run            run     = nullptr;
            const void*           task    = nullptr;
            std::mutex            thrown;       ///< Held while an index that threw stores its throw.
            std::exception_ptr    error;        ///< The throw of the lowest index that threw, under thrown until every index has finished.
            uint32_t              errorAt = 0;  ///< The index that threw error.
        };

        struct Handed {
            std::packaged_task<void()> task;
            Handed*                    next = nullptr;
        };

        static constexpr size_t   SLOTS       = 64;           ///< One for each bit of m_taken.
        static constexpr size_t   NO_SLOT     = SLOTS;        ///< Of a batch that has no slot: its waiter runs it alone.
        static constexpr uint32_t WAITING     = 1u << 31;     ///< Set in a slot's pending while its waiter sleeps on it.
        static constexpr size_t   MAX_INDICES = WAITING - 1;  ///< The most indices a slot can count.

    private:
        void work();
        void leave();
        bool runQueuedIndex();
        bool runTask();
        void takeIn();
        void sleep(uint32_t posted);
        void post(Wake reach);
        size_t takeSlot(size_t count);

        static void run(std::packaged_task<void()>& task);
        static void fill(Slot& slot, const Batch& batch);
        static std::optional<uint32_t> claim(Slot& slot);
        static void runIndex(Slot& slot, uint32_t index);
        static void retire(Slot& slot);
        static std::exception_ptr finish(Slot& slot);

    private:
        const Loops                            m_loops;
        std::atomic<bool>                      m_running{true};
        std::vector<std::thread>               m_workers;          ///< Read without a lock, because only the constructor changes its size.
        std::array<Slot, SLOTS>                m_slots;
        std::atomic<uint64_t>                  m_taken{0};         ///< One bit for each slot that a batch holds.
        std::atomic<Handed*>                   m_handed{nullptr};  ///< The tasks queued but not yet moved to m_tasks, newest first.
        std::atomic<uint32_t>                  m_posted{0};        ///< Counts the hand-offs and the shutdown. An idle worker sleeps until it changes.
        std::atomic<uint32_t>                  m_sleeping{0};      ///< How many workers are asleep on m_posted, or about to be.
        HandOffClock                           m_handOff;          ///< Times the hand-offs that wake every worker.
        std::mutex                             m_mutex;            ///< Guards m_tasks and m_live. A hand-off never takes it.
        std::deque<std::packaged_task<void()>> m_tasks;            ///< The tasks ready to run, oldest first; under m_mutex.
        std::condition_variable                m_left;             ///< Signaled when a worker's loop ends.
        size_t                                 m_live = 0;         ///< How many workers' loops have not ended; under m_mutex.
};

Pool::Pool(size_t threads, Loops loops) : m_loops(loops) {
    m_live = threads;
    for (size_t started = 0; started < threads; ++started) {
        try {
            m_workers.emplace_back([this] {
                // A task may call reportCrashes(), which makes a CrashStack on this thread too. Thread-locals are destroyed in the reverse order, so this one goes last.
                thread_local const CrashStack t_kept;
                work();
                leave();
            });
        } catch (const std::exception& e) {
            // The pool goes on with the threads that did start, even with none.
            LOG_ERROR("The system starts %zu of the pool's %zu threads: %s", started, threads, e.what());
            std::lock_guard<std::mutex> lock(m_mutex);
            m_live = started;
            break;
        }
    }
    if (m_workers.empty()) return;
    if (loops == Loops::OnCaller) {
        LOG_INFO("Thread pool: no workers, so loops run on their caller; one thread runs the tasks");
        return;
    }
    LOG_INFO("Thread pool: %zu worker(s) beside the main thread", m_workers.size());
}

void Pool::addTask(std::packaged_task<void()> && task) {
    if (!m_running) {
        LOG_WARNING("addTask after shutdownPool; the task is dropped");
        return;
    }
    // The system started no thread that would take it.
    if (m_workers.empty()) {
        run(task);
        return;
    }
    Handed* handed = new Handed{std::move(task), m_handed.load(std::memory_order_relaxed)};
    while (!m_handed.compare_exchange_weak(handed->next, handed, std::memory_order_release)) {}
    post(Wake::One);
}

void Pool::addBatch(Batch& batch, size_t count) {
    if (count == 0) return;
    // Queuing it again would refill its slot under threads that still claim from it.
    if (!VKM_GUARD(batch.m_count == 0, "a batch queued again before it was waited for")) return;
    batch.m_count = count;
    // From a worker, its indices would only come back to it, because the other workers are busy. After a shutdown no worker is left.
    const bool alone = t_isWorker || !m_running || m_loops == Loops::OnCaller;
    batch.m_slot = alone ? NO_SLOT : takeSlot(count);
    if (batch.m_slot == NO_SLOT) return;
    fill(m_slots[batch.m_slot], batch);
    post(Wake::All);
}

void Pool::waitForBatch(Batch& batch) {
    if (batch.m_count == 0) return;
    std::exception_ptr error;
    if (batch.m_slot == NO_SLOT) {
        // No worker sees this batch. The indices run in order, so the first throw is the lowest index's.
        for (size_t index = 0; index < batch.m_count; ++index) {
            VKM_PLATFORM_ZONE("Pool/Piece");
            try {
                batch.m_run(batch.m_task, index);
            } catch (...) {
                if (error) logUnrethrown(std::current_exception());
                else       error = std::current_exception();
            }
        }
    } else {
        error = finish(m_slots[batch.m_slot]);
        m_handOff.end(HandOffClock::Clock::now());
        m_taken.fetch_and(~(uint64_t{1} << batch.m_slot), std::memory_order_release);
    }
    batch.m_count = 0;
    if (error) std::rethrow_exception(error);
}

void Pool::shutdown() {
    if (!VKM_GUARD(!t_isWorker, "shutdownPool called from a pool's own thread, which would wait for itself")) return;
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const size_t asleep = m_sleeping;
        if (asleep < m_live) LOG_INFO("shutdownPool waits for %zu worker(s) still at work", m_live - asleep);
        m_running = false;
        post(Wake::All);
        m_left.wait(lock, [this] { return m_live == 0; });
    }
    for (std::thread& worker : m_workers) {
        if (worker.joinable()) worker.join();
    }

    // A queued batch is left to its waiter. The tasks are destroyed outside the lock, because what one holds may call the pool as it is destroyed.
    std::deque<std::packaged_task<void()>> dropped;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        takeIn();
        dropped.swap(m_tasks);
    }
}

void Pool::work() {
    t_isWorker = true;
    VKM_PLATFORM_THREAD_NAME("Pool worker");
    for (;;) {
        // Read before looking for work, so a hand-off that the look misses also ends the sleep below.
        const uint32_t posted = m_posted.load(std::memory_order_acquire);
        if (!m_running) return;

        if (runQueued()) continue;
        sleep(posted);
    }
}

void Pool::leave() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        --m_live;
    }
    m_left.notify_all();
}

bool Pool::runQueued() {
    // Batches go first (docs/how-it-works.md, "Threads").
    return runQueuedIndex() || runTask();
}

bool Pool::runQueuedIndex() {
    for (uint64_t taken = m_taken.load(std::memory_order_relaxed); taken != 0; taken &= taken - 1) {
        Slot& slot = m_slots[static_cast<size_t>(__builtin_ctzll(taken))];
        if (const std::optional<uint32_t> index = claim(slot)) {
            runIndex(slot, *index);
            return true;
        }
    }
    return false;
}

bool Pool::runTask() {
    std::packaged_task<void()> task;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_tasks.empty()) takeIn();
        if (m_tasks.empty()) return false;
        task = std::move(m_tasks.front());
        m_tasks.pop_front();
    }
    run(task);
    return true;
}

void Pool::run(std::packaged_task<void()>& task) {
    // Nobody waits for this task, so its throw is logged here.
    VKM_PLATFORM_ZONE("Pool/Task");
    std::future<void> done = task.get_future();
    task();
    try {
        done.get();
    } catch (const std::exception& e) {
        LOG_ERROR("A pool task threw: %s", e.what());
    } catch (...) {
        LOG_ERROR("A pool task threw something no std::exception");
    }
}

void Pool::takeIn() {
    // The caller holds m_mutex.
    const auto oldest = static_cast<std::ptrdiff_t>(m_tasks.size());
    Handed* handed    = m_handed.exchange(nullptr, std::memory_order_acquire);
    while (handed) {
        m_tasks.push_back(std::move(handed->task));
        Handed* next = handed->next;
        delete handed;
        handed = next;
    }
    // m_handed lists the newest task first.
    std::reverse(m_tasks.begin() + oldest, m_tasks.end());
}

void Pool::sleep(uint32_t posted) {
    // A worker counts itself before it checks m_posted, and post() raises m_posted before it reads the count. So either the worker sees the hand-off or post() sees the worker.
    const HandOffClock::Clock::rep seen = m_handOff.newest();
    m_sleeping.fetch_add(1);
    waitWhile(m_posted, posted);
    m_sleeping.fetch_sub(1);
    if (m_handOff.newest() != seen) m_handOff.arrive(HandOffClock::Clock::now(), m_workers.size() + 1);
}

void Pool::post(Wake reach) {
    m_posted.fetch_add(1);
    if (m_sleeping.load() == 0) return;
    if (reach == Wake::One) {
        wake(m_posted, reach);
        return;
    }
    const HandOffClock::Clock::time_point begun = HandOffClock::Clock::now();
    m_handOff.begin(begun);
    wake(m_posted, reach);
    m_handOff.posted(HandOffClock::Clock::now() - begun);
}

size_t Pool::takeSlot(size_t count) {
    uint64_t taken = m_taken.load(std::memory_order_relaxed);
    while (count <= MAX_INDICES && taken != ~uint64_t{0}) {
        const size_t slot  = static_cast<size_t>(__builtin_ctzll(~taken));
        const uint64_t bit = uint64_t{1} << slot;
        if (m_taken.compare_exchange_weak(taken, taken | bit, std::memory_order_acquire)) return slot;
    }
    LOG_WARNING(
        "A batch of %zu indices has no slot (%zu are queued at most, of %zu indices each); its waiter runs it alone",
        count,
        SLOTS,
        MAX_INDICES
    );
    return NO_SLOT;
}

void Pool::fill(Slot& slot, const Batch& batch) {
    slot.run  = batch.m_run;
    slot.task = batch.m_task;
    slot.pending.store(static_cast<uint32_t>(batch.m_count), std::memory_order_relaxed);
    // Stored last, so a thread that claims an index also sees the other fields.
    slot.claims.store(static_cast<uint64_t>(batch.m_count) << 32, std::memory_order_release);
}

std::optional<uint32_t> Pool::claim(Slot& slot) {
    // Look before writing, so threads that pass a slot with no index left do not take its cache line from each other.
    const uint64_t seen = slot.claims.load(std::memory_order_relaxed);
    if (static_cast<uint32_t>(seen) >= seen >> 32) return std::nullopt;

    // If the slot was refilled since the look, this claims an index of the new run, which is just as good.
    const uint64_t claims = slot.claims.fetch_add(1, std::memory_order_acquire);
    const auto index = static_cast<uint32_t>(claims);
    if (index >= claims >> 32) return std::nullopt;
    return index;
}

void Pool::runIndex(Slot& slot, uint32_t index) {
    VKM_PLATFORM_ZONE("Pool/Piece");
    // The index must finish even if it throws, or its waiter would wait forever.
    try {
        slot.run(slot.task, index);
    } catch (...) {
        // The throw of the lowest index is kept, so the waiter rethrows the same one every run.
        std::exception_ptr other = std::current_exception();
        {
            std::lock_guard<std::mutex> lock(slot.thrown);
            if (!slot.error || index < slot.errorAt) {
                std::swap(slot.error, other);
                slot.errorAt = index;
            }
        }
        if (other) logUnrethrown(other);
    }
    retire(slot);
}

void Pool::retire(Slot& slot) {
    if (slot.pending.fetch_sub(1, std::memory_order_acq_rel) == (WAITING | 1)) wake(slot.pending, Wake::One);
}

std::exception_ptr Pool::finish(Slot& slot) {
    while (const std::optional<uint32_t> index = claim(slot)) runIndex(slot, *index);

    // The caller's wait for the pieces other threads still run.
    VKM_PLATFORM_ZONE("Pool/Join");
    uint32_t pending = slot.pending.load(std::memory_order_acquire);
    while ((pending & ~WAITING) != 0) {
        // WAITING is set before the sleep, so the thread that finishes the last index knows to wake the waiter.
        const uint32_t marked = pending | WAITING;
        if (pending == marked || slot.pending.compare_exchange_weak(pending, marked)) {
            waitWhile(slot.pending, marked);
        }
        pending = slot.pending.load(std::memory_order_acquire);
    }
    return std::exchange(slot.error, nullptr);
}

} // namespace Detail

namespace {

using Loops = Detail::Pool::Loops;

struct Shape {
    size_t threads = 0;
    Loops  loops   = Loops::Shared;
};

constexpr Shape SERIAL{1, Loops::OnCaller};  ///< Without workers: a task still needs a thread.

// The pool is made in bytes that nothing destroys. Windows ends the workers before it destroys the static objects of a DLL, so a destructor that joins them would wait there for good.
alignas(Detail::Pool) unsigned char g_poolStorage[sizeof(Detail::Pool)];

std::mutex                 g_poolMutex;      ///< Held while the pool is made, so that only one ever is.
std::atomic<Detail::Pool*> g_pool{nullptr};  ///< Null until the pool is made.

Shape defaultShape() {
    size_t cores = physicalCores();
    if (cores == 0) {
        cores = logicalCpuCount();
        LOG_WARNING("The system names no physical cores; the pool is sized by %zu logical CPUs", cores);
    }
    // One worker is kept on one CPU too. Without it, a batch would not begin until its caller waits for it.
    return {std::max<size_t>(cores, 2) - 1, Loops::Shared};
}

void makePool(Shape shape) {
    // The caller holds g_poolMutex, and no pool exists yet.
    g_pool.store(new (g_poolStorage) Detail::Pool(shape.threads, shape.loops), std::memory_order_release);
}

Detail::Pool& pool() {
    if (Detail::Pool* made = g_pool.load(std::memory_order_acquire)) return *made;
    std::lock_guard<std::mutex> lock(g_poolMutex);
    if (!g_pool) makePool(defaultShape());
    return *g_pool;
}

} // namespace

void Detail::addTask(std::packaged_task<void()> && task) {
    pool().addTask(std::move(task));
}

void Detail::shareLoop(size_t count, void* body, RunItems run) {
    using Clock = HandOffClock::Clock;

    const size_t threads = count < 3 || t_isWorker ? 1 : pool().workerCount() + 1;
    size_t done = 0;
    if (threads > 1) {
        const Clock::time_point begun = Clock::now();
        const Clock::duration handOff = pool().handOffCost();
        const double handOffUs = std::chrono::duration<double, std::micro>(handOff).count();
        VKM_PLATFORM_PLOT("Pool/HandOff us", handOffUs);
        Clock::time_point looked      = begun;
        LoopPace pace(begun);
        // Each look comes after twice as many items as the last, as in exponential search (Bentley and Yao 1976). The last item is never worth a worker.
        for (size_t step = 1; done + step + 1 < count; step *= 2) {
            run(body, done, done + step);
            done += step;
            // Only what the workers would take off the caller saves it time.
            const size_t left = count - done;
            looked            = Clock::now();
            if (!pace.outlasts(looked, step, left - left / threads, handOff)) continue;

            const Pieces pieces(left, threads, pace.within(handOff / (threads * threads)));
            const auto runPiece = [&](size_t piece) {
                const auto [first, end] = pieces[piece];
                run(body, done + first, done + end);
            };
            Batch batch(runPiece);
            addBatch(batch, pieces.count());
            waitForBatch(batch);
            return;
        }
        pool().keep(looked - begun);
    }
    run(body, done, count);
}

std::chrono::steady_clock::duration Detail::handOffCost() {
    return pool().handOffCost();
}

size_t Detail::sleepingWorkers() {
    return pool().sleepingWorkers();
}

Batch::~Batch() {
    // Asked here, because waitForBatch() would make the pool.
    if (m_count == 0) return;
    try {
        waitForBatch(*this);
    } catch (...) {
        logUnrethrown(std::current_exception());
    }
}

void addBatch(Batch& batch, size_t count) {
    pool().addBatch(batch, count);
}

void waitForBatch(Batch& batch) {
    pool().waitForBatch(batch);
}

bool runQueued() {
    return pool().runQueued();
}

size_t logicalCpuCount() {
    size_t cpus = 0;
#if defined(_WIN32)
    const DWORD_PTR narrowed = narrowedAffinity();
    if (narrowed != 0) cpus = static_cast<size_t>(__builtin_popcountll(narrowed));
    else               cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
#elif defined(__linux__)
    cpu_set_t allowed;
    if (processAffinity(allowed)) cpus = static_cast<size_t>(CPU_COUNT(&allowed));
#endif
    if (cpus == 0) cpus = std::thread::hardware_concurrency();
    return std::max<size_t>(cpus, 1);
}

void startPool(size_t workers) {
    std::lock_guard<std::mutex> lock(g_poolMutex);
    // An existing pool already runs work sized for its workers.
    if (!VKM_GUARD(!g_pool, "startPool once the pool is made or shut down")) return;
    makePool(workers > 0 ? Shape{workers, Loops::Shared} : SERIAL);
}

void shutdownPool() {
    Detail::Pool* made = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_poolMutex);
        // A pool that was never used is made with no threads, and a later first use finds it.
        if (!g_pool) makePool({});
        made = g_pool;
    }
    made->shutdown();
}

bool isWorkerThread() {
    return t_isWorker;
}

size_t workerCount() {
    return pool().workerCount();
}

} // namespace Vkm::Platform
