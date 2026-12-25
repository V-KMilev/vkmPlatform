// Tests the thread pool: parallelFor, batches and background tasks.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
    #include "vkm_platform/windows_api.h"
#else
    #include <unistd.h>
#endif

#if defined(__linux__)
    #include <sched.h>
    #include <sys/resource.h>

    #include <fstream>
    #include <set>
    #include <utility>
#endif

#include "vkm_log/assert.h"

#include "vkm_platform/detail/hand_off_clock.h"
#include "vkm_platform/detail/loop_split.h"
#include "vkm_platform/threading/thread_pool.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

namespace {

using Vkm::Platform::Batch;
using Vkm::Platform::addBatch;
using Vkm::Platform::addTask;
using Vkm::Platform::logicalCpuCount;
using Vkm::Platform::parallelFor;
using Vkm::Platform::runQueued;
using Vkm::Platform::shutdownPool;
using Vkm::Platform::startPool;
using Vkm::Platform::waitForBatch;
using Vkm::Platform::workerCount;
using Vkm::Platform::Detail::HandOffClock;
using Vkm::Platform::Detail::LoopPace;
using Vkm::Platform::Detail::Pieces;
using Vkm::Platform::Detail::handOffCost;
using Vkm::Platform::Detail::sleepingWorkers;

using Clock = std::chrono::steady_clock;

using std::chrono::microseconds;

size_t workers() {
    if (workerCount() == 0) Vkm::Test::skip("the pool has no workers on this machine");
    return workerCount();
}

Clock::duration learnedHandOff(size_t sleepers) {
    // Each index waits until all have begun, so every worker is up, and has told the pool, before the batch ends.
    std::atomic<size_t> begun{0};
    const auto index = [&](size_t) {
        begun.fetch_add(1);
        while (begun.load() <= sleepers) {}
    };
    const auto learns = [&] {
        WAIT_FOR(sleepingWorkers() == sleepers);
        begun = 0;
        Batch batch(index);
        addBatch(batch, sleepers + 1);
        waitForBatch(batch);
        WAIT_FOR(sleepingWorkers() == sleepers);
        return handOffCost() > Clock::duration::zero();
    };
    WAIT_FOR(learns());
    return handOffCost();
}

} // namespace

TEST("parallelFor() runs every index exactly once, for any count and grain") {
    int wrong = 0;
    const size_t counts[] = {0, 1, 2, 3, 4, 7, 8, 9, 15, 16, 17, 63, 64, 65, 1000, 5000};
    for (const size_t count : counts) {
        for (const size_t grain : {0u, 1u, 8u, 16u, 5000u}) {
            std::vector<std::atomic<int>> runs(count);
            parallelFor(count, grain, [&](size_t i) { runs[i].fetch_add(1); });
            for (const std::atomic<int>& run : runs) wrong += run.load() != 1;
        }
        // Without a grain, a loop of light items stays on its caller, and one whose first item takes long is shared.
        for (const auto first : {microseconds(0), microseconds(1000)}) {
            std::vector<std::atomic<int>> runs(count);
            parallelFor(count, [&](size_t i) {
                const Clock::time_point begun = Clock::now();
                while (i == 0 && Clock::now() - begun < first) {}
                runs[i].fetch_add(1);
            });
            for (const std::atomic<int>& run : runs) wrong += run.load() != 1;
        }
    }
    CHECK(wrong == 0);
}

TEST("parallelFor() without a grain shares a loop with the workers") {
    workers();
    // No hand-off was timed yet, so the loop is shared as soon as an item has taken any time. Each later item of the caller's waits for one that runs on another thread.
    const std::thread::id caller = std::this_thread::get_id();
    std::atomic<bool> elsewhere{false};
    parallelFor(1000, [&](size_t i) {
        const Clock::time_point begun = Clock::now();
        while (Clock::now() == begun) {}
        if (std::this_thread::get_id() != caller) elsewhere = true;
        else if (i != 0)                          WAIT_FOR(elsewhere.load());
    });
    CHECK(elsewhere.load());
}

TEST("a loop that turns heavy late is shared once it does") {
    const Clock::duration handOff = learnedHandOff(workers());
    // Light up to item 400 of 1366, past the last look of steps four times longer (item 341), and as long as a hand-off for each item after.
    const std::thread::id caller = std::this_thread::get_id();
    std::atomic<bool> elsewhere{false};
    parallelFor(1366, [&](size_t i) {
        if (i < 400) return;
        if (std::this_thread::get_id() != caller) elsewhere = true;
        const Clock::time_point begun = Clock::now();
        while (Clock::now() - begun < handOff) {}
    });
    CHECK(elsewhere.load());
}

TEST("a loop is worth sharing once what is left of it outlasts a hand-off") {
    const Clock::time_point begun{};
    const auto after = [&](int us) { return begun + microseconds(us); };
    constexpr microseconds HAND_OFF(20);

    // Items of 1 us, with 3 us of each look's own. The first look cannot tell the two apart, and the second can.
    LoopPace steady(begun);
    CHECK(!steady.outlasts(after(4), 1, 99, HAND_OFF));
    CHECK(steady.outlasts(after(11), 4, 21, HAND_OFF));
    LoopPace few(begun);
    CHECK(!few.outlasts(after(4), 1, 99, HAND_OFF));
    CHECK(!few.outlasts(after(11), 4, 20, HAND_OFF));

    // A first item that was slow alone does not speak for the others.
    LoopPace cold(begun);
    CHECK(!cold.outlasts(after(19), 1, 99, HAND_OFF));
    CHECK(!cold.outlasts(after(23), 4, 99, HAND_OFF));
    CHECK(cold.outlasts(after(39), 16, 99, HAND_OFF));

    // One that took as long as a hand-off does.
    LoopPace slow(begun);
    CHECK(slow.outlasts(after(20), 1, 2, HAND_OFF));

    // With nothing known of a hand-off, any time is enough. With the longest there is, none is.
    LoopPace unknown(begun);
    CHECK(unknown.outlasts(begun + Clock::duration(1), 1, 2, Clock::duration::zero()));
    LoopPace never(begun);
    CHECK(!never.outlasts(after(1000000), 1, 1000000, Clock::duration::max()));
}

TEST("a loop's pace tells how many of its items fill a span") {
    const Clock::time_point begun{};
    LoopPace pace(begun);

    // Items of 2 us.
    CHECK(!pace.outlasts(begun + microseconds(2), 1, 99, microseconds(20)));
    CHECK(pace.outlasts(begun + microseconds(10), 4, 99, microseconds(20)));
    CHECK(pace.within(microseconds(9)) == 4);
    CHECK(pace.within(microseconds(2)) == 1);
    CHECK(pace.within(microseconds(1)) == 1);
    CHECK(pace.within(Clock::duration::zero()) == 1);
}

TEST("the pool learns what a hand-off costs from every worker that is up after it") {
    const Clock::time_point begun = Clock::time_point{} + std::chrono::hours(1);
    const auto after = [&](int us) { return begun + microseconds(us); };

    HandOffClock clock;
    CHECK(clock.cost(3) == Clock::duration::zero());
    clock.begin(begun);
    clock.posted(microseconds(2));
    // A worker that was up before the hand-off began does not count.
    clock.arrive(begun - microseconds(1), 3);
    CHECK(clock.cost(3) == Clock::duration::zero());

    // The first worker up gives the caller's wake at the end, and the wakes until the others' are in.
    clock.arrive(after(6), 3);
    CHECK(clock.cost(3) == microseconds(8));
    clock.arrive(after(6), 3);
    CHECK(clock.cost(3) == microseconds(8));
    clock.begin(after(1000));
    CHECK(clock.cost(3) == microseconds(9));

    // A worker that comes very late raises what the wakes add up to by half.
    clock.arrive(after(1006), 3);
    clock.arrive(after(1100), 3);
    clock.begin(after(2000));
    CHECK(clock.cost(3) == std::chrono::nanoseconds(10500));

    // A loop that sharing could not have shortened by more than waking the workers takes adds nothing.
    clock.keep(microseconds(3), 3);
    CHECK(clock.cost(3) == std::chrono::nanoseconds(10500));
    // Once what the loops kept could have saved adds up to the cost, it falls to what waking the workers takes the caller.
    clock.keep(microseconds(12), 3);
    clock.keep(microseconds(9), 3);
    CHECK(clock.cost(3) == std::chrono::nanoseconds(10500));
    clock.keep(microseconds(4), 3);
    CHECK(clock.cost(3) == microseconds(2));
    // The next hand-off joins the mean. It would still keep the heaviest of those loops, so the next forgetting waits for twice the cost.
    clock.begin(after(3000000));
    clock.arrive(after(3000030), 3);
    CHECK(clock.cost(3) == std::chrono::nanoseconds(13500));
    clock.keep(microseconds(30), 3);
    CHECK(clock.cost(3) == std::chrono::nanoseconds(13500));
    clock.keep(microseconds(30), 3);
    CHECK(clock.cost(3) == microseconds(2));
    // One that would share the heaviest of them waits for the cost alone again.
    clock.begin(after(4000000));
    clock.arrive(after(4000010), 3);
    CHECK(clock.cost(3) == std::chrono::nanoseconds(16250));
    clock.keep(microseconds(30), 3);
    CHECK(clock.cost(3) == microseconds(2));

    // A worker up after the work was done held it back for as long as the work took, and no more.
    HandOffClock late;
    late.begin(begun);
    late.end(after(5));
    late.arrive(after(400), 5);
    CHECK(late.cost(5) == microseconds(6));
    // An end from before a hand-off began holds back none of its workers.
    late.begin(after(1000));
    late.arrive(after(1004), 5);
    CHECK(late.cost(5) == std::chrono::nanoseconds(5500));
}

TEST("a worker that a task wakes teaches the pool nothing of hand-offs") {
    const size_t sleepers = workers();
    WAIT_FOR(sleepingWorkers() == sleepers);
    std::atomic<bool> ran{false};
    addTask([&ran] { ran = true; });
    WAIT_FOR(ran.load());
    WAIT_FOR(sleepingWorkers() == sleepers);
    CHECK(handOffCost() == Clock::duration::zero());
}

TEST("a worker up after a batch's work was done counts as long as the work took") {
    const size_t sleepers = workers();
    WAIT_FOR(sleepingWorkers() == sleepers);
    const auto index = [](size_t) {};
    const Clock::time_point begun = Clock::now();
    Batch batch(index);
    addBatch(batch, 1);
    waitForBatch(batch);
    const Clock::duration took = Clock::now() - begun;
    WAIT_FOR(handOffCost() > Clock::duration::zero());
    // The first worker's wake, and the wakes until the others' are in, each no longer than the work.
    CHECK(handOffCost() <= took + took / static_cast<Clock::rep>(sleepers + 1));
}

TEST("a pool forgets what a hand-off costs once loops kept on their caller could have saved as much") {
    // Loops of three items look at the clock once, after the first, which takes half a hand-off: too early to share them.
    const auto forgets = [] {
        const Clock::duration learned = learnedHandOff(workers());
        while (handOffCost() == learned)
            parallelFor(3, [&](size_t i) {
                const Clock::time_point begun = Clock::now();
                while (i == 0 && Clock::now() - begun < learned / 2) {}
            });
        // A cost learned again, by a loop that a pause of the system got shared, falls by half at most.
        return handOffCost() < learned / 2;
    };
    WAIT_FOR(forgets());
    // What waking the workers takes the caller, so a loop too light for any hand-off is still kept.
    CHECK(handOffCost() > Clock::duration::zero());
}

TEST("a shared loop is cut into pieces that shrink, with every item in one of them") {
    int wrong = 0;
    for (size_t shortest : {1, 2, 7, 64}) {
        for (size_t threads = 1; threads <= 9; ++threads) {
            for (size_t items = 1; items <= 600; ++items) {
                const Pieces pieces(items, threads, shortest);
                size_t next = 0;
                for (size_t piece = 0; piece < pieces.count(); ++piece) {
                    const auto [first, end] = pieces[piece];
                    const size_t size = end - first;
                    const size_t left = items - next;
                    wrong += first != next || end <= first;
                    // No longer than a thread's share of what is left, and no shorter than asked for, but for the last one.
                    wrong += size > std::max(shortest, left / threads + 1);
                    wrong += size < shortest && end != items;
                    next = end;
                }
                wrong += next != items;
            }
        }
    }
    CHECK(wrong == 0);
    // Half of the loop in the first round, and the shortest pieces at the end.
    const Pieces pieces(1 << 20, 8, 16);
    CHECK(pieces[0] == std::pair<size_t, size_t>(0, (1 << 20) / 16));
    CHECK(pieces[pieces.count() - 1] == std::pair<size_t, size_t>((1 << 20) - 16, 1 << 20));
}

TEST("batches queued from several threads at once each run every index once") {
    // The callers refill the slots as fast as they become free, so a worker that comes late claims an index of the next run.
    constexpr size_t CALLERS = 4;
    constexpr int    ROUNDS  = 2000;
    constexpr size_t COUNT   = 33;
    std::atomic<int>         wrong{0};
    std::vector<std::thread> callers;
    for (size_t c = 0; c < CALLERS; ++c) {
        callers.emplace_back([&] {
            std::vector<std::atomic<int>> runs(COUNT);
            const auto index = [&](size_t i) { runs[i].fetch_add(1); };
            Batch batch(index);
            for (int round = 1; round <= ROUNDS; ++round) {
                addBatch(batch, COUNT);
                waitForBatch(batch);
                for (const std::atomic<int>& run : runs) wrong += run.load() != round;
            }
        });
    }
    for (std::thread& caller : callers) caller.join();
    CHECK(wrong.load() == 0);
    // A slot becomes free once its batch is waited for.
    CHECK(Vkm::Test::countInLog("has no slot") == 0);
}

TEST("a batch wakes every worker, so its indices run side by side") {
    const size_t threads = workers() + 1;
    // Only the batch's wake can reach a worker that sleeps.
    WAIT_FOR(sleepingWorkers() == threads - 1);

    // Each index waits until every thread has one, which takes every worker.
    std::atomic<size_t> running{0};
    const auto index = [&](size_t) {
        running.fetch_add(1);
        WAIT_FOR(running.load() == threads);
    };
    Batch batch(index);
    addBatch(batch, threads);
    waitForBatch(batch);
    CHECK(running.load() == threads);
}

TEST("a batch that finds no free slot in the pool runs on the thread that waits for it") {
    // More than the pool's 64 slots, all queued before any is waited for.
    constexpr size_t BATCHES = 70;
    const std::thread::id waiter = std::this_thread::get_id();
    std::atomic<int> ran{0};
    std::atomic<int> elsewhere{0};
    const auto index = [&](size_t) { ran.fetch_add(1); };
    const auto slotless = [&](size_t) {
        ran.fetch_add(1);
        elsewhere += std::this_thread::get_id() != waiter;
    };
    std::vector<std::unique_ptr<Batch>> batches;
    for (size_t b = 0; b < BATCHES; ++b) {
        batches.push_back(b < 64 ? std::make_unique<Batch>(index) : std::make_unique<Batch>(slotless));
        addBatch(*batches.back(), 10);
    }
    for (const std::unique_ptr<Batch>& batch : batches) waitForBatch(*batch);
    CHECK(ran.load() == static_cast<int>(BATCHES * 10));
    CHECK(elsewhere.load() == 0);
    CHECK(Vkm::Test::countInLog("has no slot") == static_cast<int>(BATCHES - 64));
}

TEST("a batch that is destroyed before anybody waited for it has run every index") {
    constexpr int COUNT = 100;
    std::atomic<int> ran{0};
    const auto index = [&](size_t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ran.fetch_add(1);
    };
    {
        Batch batch(index);
        addBatch(batch, COUNT);
    }
    CHECK(ran.load() == COUNT);
}

TEST("a throw in a batch that is destroyed before anybody waited for it is logged") {
    const auto index = [](size_t i) {
        if (i == 1) throw std::runtime_error("nobody's");
    };
    {
        Batch batch(index);
        addBatch(batch, 3);
    }
    CHECK(Vkm::Test::countInLog("nobody's") == 1);
}

TEST("a batch that was never queued makes no pool as it is destroyed") {
    {
        const auto index = [](size_t) {};
        const Batch batch(index);
    }
    CHECK(Vkm::Test::countInLog("Thread pool") == 0);
}

TEST("parallelFor() called on a worker runs the whole range on that worker") {
    workers();
    std::atomic<bool>            done{false};
    std::mutex                   mutex;
    std::vector<std::thread::id> threads;
    std::thread::id              worker;
    addTask([&] {
        worker = std::this_thread::get_id();
        // Each index runs long enough for an idle worker to wake and claim some, if the range were shared.
        const auto note = [&](size_t) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
            std::lock_guard<std::mutex> lock(mutex);
            threads.push_back(std::this_thread::get_id());
        };
        parallelFor(500, 1, note);
        parallelFor(500, note);
        done = true;
    });
    WAIT_FOR(done.load());
    CHECK(threads.size() == 1000u);
    int elsewhere = 0;
    for (const std::thread::id id : threads) elsewhere += id != worker;
    CHECK(elsewhere == 0);
    CHECK(worker != std::this_thread::get_id());
}

TEST("an exception in parallelFor() reaches the caller after every other chunk has run") {
    std::atomic<int> ran{0};
    std::string      caught;
    try {
        // Each chunk is one index, so a throw ends only its own chunk.
        parallelFor(4000, 1, [&](size_t i) {
            ran.fetch_add(1);
            if (i == 2357) throw std::runtime_error("index 2357");
        });
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "index 2357");
    CHECK(ran.load() == 4000);

    // The queued chunks are still waited for, and the pool works afterwards.
    std::atomic<int> queued{0};
    try {
        parallelFor(4000, 1, [&](size_t i) {
            if (i == 0) throw std::runtime_error("the caller's");
            queued.fetch_add(1);
        });
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "the caller's");
    CHECK(queued.load() == 3999);
    std::atomic<int> after{0};
    parallelFor(4000, 10, [&](size_t) { after.fetch_add(1); });
    CHECK(after.load() == 4000);
}

TEST("when several chunks throw, parallelFor() rethrows one and logs the others") {
    // The caller's own chunk and a queued one both throw.
    std::string caught;
    try {
        parallelFor(4000, 1, [&](size_t i) {
            if (i == 0) throw std::runtime_error("the caller's");
            if (i == 3001) throw std::runtime_error("index 3001");
        });
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "the caller's");
    CHECK(Vkm::Test::logText().find("index 3001") != std::string::npos);

    // Two queued chunks throw, the higher one first. Its throw is kept before its thread runs another chunk.
    workers();
    caught.clear();
    std::thread::id   thrower;
    std::atomic<bool> higherThrew{false};
    std::atomic<bool> higherKept{false};
    try {
        parallelFor(4000, 1, [&](size_t i) {
            if (higherThrew.load() && std::this_thread::get_id() == thrower) higherKept = true;
            if (i == 2003) {
                thrower     = std::this_thread::get_id();
                higherThrew = true;
                throw std::runtime_error("index 2003");
            }
            if (i == 1002) {
                WAIT_FOR(higherKept.load());
                throw std::runtime_error("index 1002");
            }
        });
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "index 1002");
    CHECK(Vkm::Test::logText().find("index 2003") != std::string::npos);

    // On a worker, the waiter runs every chunk itself.
    caught.clear();
    std::atomic<bool> done{false};
    addTask([&] {
        try {
            parallelFor(4000, 1, [](size_t i) {
                if (i == 1002 || i == 2003) throw std::runtime_error("index " + std::to_string(i));
            });
        } catch (const std::runtime_error& e) {
            caught = e.what();
        }
        done = true;
    });
    WAIT_FOR(done.load());
    CHECK(caught == "index 1002");
}

TEST("parallelFor() without a grain rethrows the throw of the lowest index") {
    for (const size_t lower : {size_t{0}, size_t{1}, size_t{1002}}) {
        // Item 0 outlasts a hand-off, so the loop is shared once it ends, unless it throws.
        WAIT_FOR(sleepingWorkers() == workerCount());
        const Clock::duration handOff = handOffCost();
        std::string caught;
        try {
            parallelFor(4000, [&](size_t i) {
                const Clock::time_point begun = Clock::now();
                while (i == 0 && Clock::now() - begun <= handOff) {}
                if (i == lower || i == 2003) throw std::runtime_error("index " + std::to_string(i));
            });
        } catch (const std::runtime_error& e) {
            caught = e.what();
        }
        CHECK(caught == "index " + std::to_string(lower));
    }
}

TEST("a batch does not wait for the background tasks that hold the workers") {
    workers();
    std::atomic<size_t> held{0};
    std::atomic<size_t> finished{0};
    std::atomic<bool>   release{false};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&] {
            held.fetch_add(1);
            WAIT_FOR(release.load());
            finished.fetch_add(1);
        });
    }
    WAIT_FOR(held.load() == workerCount());

    std::atomic<int>  ran{0};
    std::atomic<bool> done{false};
    std::thread       caller([&] {
        parallelFor(1000, 1, [&](size_t) { ran.fetch_add(1); });
        done = true;
    });
    WAIT_FOR(done.load());
    CHECK(ran.load() == 1000);
    CHECK(finished.load() == 0u);
    release = true;
    caller.join();
    WAIT_FOR(finished.load() == workerCount());
}

TEST("a batch runs before a background task that was queued first") {
    workers();

    // Every worker is held, and then one is let go. What it takes next shows the order.
    std::atomic<size_t> held{0};
    std::atomic<size_t> gate{0};
    std::atomic<size_t> finished{0};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&, i] {
            held.fetch_add(1);
            WAIT_FOR(gate.load() > i);
            finished.fetch_add(1);
        });
    }
    WAIT_FOR(held.load() == workerCount());

    std::mutex               mutex;
    std::vector<std::string> order;

    const auto note = [&](const char* what) {
        std::lock_guard<std::mutex> lock(mutex);
        order.push_back(what);
    };
    addTask([&] { note("task"); });
    const auto index = [&](size_t) { note("batch"); };
    Batch batch(index);
    addBatch(batch, 1);

    gate = 1;
    const auto bothRan = [&] {
        std::lock_guard<std::mutex> lock(mutex);
        return order.size() == 2u;
    };
    WAIT_FOR(bothRan());
    CHECK(order == std::vector<std::string>{"batch", "task"});
    gate = workerCount();
    waitForBatch(batch);
    // The held tasks read this test's locals.
    WAIT_FOR(finished.load() == workerCount());
}

TEST("runQueued() runs batches before tasks, and tasks in the order they were queued") {
    workers();

    // Every worker is held, so whatever is queued waits for the caller.
    std::atomic<size_t> held{0};
    std::atomic<bool>   release{false};
    std::atomic<size_t> finished{0};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&] {
            held.fetch_add(1);
            WAIT_FOR(release.load());
            finished.fetch_add(1);
        });
    }
    WAIT_FOR(held.load() == workerCount());

    // Only this thread runs the queued work, so the notes need no lock.
    std::vector<std::string>     order;
    std::vector<std::thread::id> threads;

    const auto note = [&](const char* what) {
        order.push_back(what);
        threads.push_back(std::this_thread::get_id());
    };
    addTask([&] { note("task 1"); });
    addTask([&] { note("task 2"); });
    const auto index = [&](size_t) { note("batch"); };
    Batch batch(index);
    addBatch(batch, 1);

    CHECK(runQueued());
    CHECK(runQueued());
    CHECK(runQueued());
    CHECK(!runQueued());
    CHECK(order == std::vector<std::string>{"batch", "task 1", "task 2"});
    CHECK(threads == std::vector<std::thread::id>(3, std::this_thread::get_id()));
    waitForBatch(batch);
    release = true;
    // The held tasks read this test's locals.
    WAIT_FOR(finished.load() == workerCount());
}

TEST("an exception in a background task is logged, and its worker goes on") {
    workers();
    addTask([] { throw std::runtime_error("the task's own words"); });
    std::atomic<bool> later{false};
    addTask([&] { later = true; });
    WAIT_FOR(later.load());
    WAIT_FOR(Vkm::Test::countInLog("A pool task threw: the task's own words") == 1);
}

TEST("a background task can be move-only or a std::packaged_task") {
    workers();
    std::atomic<int> seen{0};
    addTask([owned = std::make_unique<int>(41), &seen] { seen = *owned + 1; });

    std::packaged_task<int()> gives([] { return 42; });
    std::future<int> given = gives.get_future();
    addTask(std::move(gives));
    std::packaged_task<int()> throws([]() -> int { throw std::runtime_error("its own words"); });
    std::future<int> thrown = throws.get_future();
    addTask(std::move(throws));

    CHECK(given.get() == 42);
    std::string caught;
    try {
        static_cast<void>(thrown.get());
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "its own words");
    WAIT_FOR(seen.load() == 42);
    // The task's future took the throw.
    CHECK(Vkm::Test::logText().find("threw") == std::string::npos);
}

TEST("parallelFor() runs every index even when the pool shuts down while it runs") {
    workers();

    // Held until shutdownPool() has begun, so no worker claims an index on its way out.
    std::atomic<size_t> held{0};
    std::atomic<bool>   release{false};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&] {
            held.fetch_add(1);
            WAIT_FOR(release.load());
        });
    }
    WAIT_FOR(held.load() == workerCount());

    std::atomic<bool> inChunk{false};
    std::atomic<bool> stopped{false};
    std::atomic<int>  ran{0};
    std::thread       caller([&] {
        parallelFor(1000, 1, [&](size_t i) {
            // Index 0 is the caller's own chunk, and it runs during the whole shutdown.
            if (i == 0) {
                inChunk = true;
                WAIT_FOR(stopped.load());
            }
            ran.fetch_add(1);
        });
    });
    WAIT_FOR(inChunk.load());

    std::thread stopper([] { shutdownPool(); });
    // A refused task shows that shutdownPool() has begun.
    const auto refused = [] {
        addTask([] {});
        return Vkm::Test::countInLog("addTask after shutdown") > 0;
    };
    WAIT_FOR(refused());
    release = true;
    stopper.join();
    stopped = true;
    caller.join();
    CHECK(ran.load() == 1000);
}

TEST("the worker count can be read while another thread shuts the pool down") {
    const size_t before = workers();

    std::atomic<bool> asking{false};
    std::atomic<bool> stopped{false};
    std::atomic<int>  wrong{0};
    std::thread       asker([&] {
        while (!stopped) {
            const size_t now = workerCount();
            wrong += now != before && now != 0;
            asking = true;
        }
    });
    WAIT_FOR(asking.load());
    shutdownPool();
    stopped = true;
    asker.join();
    CHECK(wrong.load() == 0);
    CHECK(workerCount() == 0u);
}

TEST("a task that the shutdown drops can still call the pool while it is destroyed") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        std::atomic<bool>   release{false};
        std::atomic<size_t> held{0};
        for (size_t i = 0; i < workerCount(); ++i) {
            addTask([&] {
                ++held;
                WAIT_FOR(release.load());
            });
        }
        WAIT_FOR(held.load() == workerCount());
        std::atomic<bool> called{false};
        {
            // Queued behind the held workers, so the shutdown drops it. Destroying its last copy runs queued work, which takes the pool's lock.
            const std::shared_ptr<void> calls(nullptr, [&](void*) {
                runQueued();
                called = true;
            });
            addTask([calls] {});
        }
        std::thread stopper([] { shutdownPool(); });
        // A refused task shows that shutdownPool() has begun.
        const auto refused = [] {
            addTask([] {});
            return Vkm::Test::countInLog("addTask after shutdown") > 0;
        };
        WAIT_FOR(refused());
        release = true;
        stopper.join();
        CHECK(called.load());
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("after the shutdown, which starts no pool, loops run on their caller and background tasks are refused") {
    shutdownPool();
    shutdownPool();
    CHECK(Vkm::Test::countInLog("Thread pool") == 0);
    CHECK(workerCount() == 0u);

    std::vector<std::thread::id> threads;
    const auto note = [&](size_t) { threads.push_back(std::this_thread::get_id()); };
    parallelFor(300, 1, note);
    CHECK(threads == std::vector<std::thread::id>(300, std::this_thread::get_id()));

    threads.clear();
    Batch batch(note);
    addBatch(batch, 300);
    bool taken = true;
    std::thread([&] { taken = runQueued(); }).join();
    CHECK(!taken);
    waitForBatch(batch);
    CHECK(threads == std::vector<std::thread::id>(300, std::this_thread::get_id()));

    std::atomic<bool> ran{false};
    addTask([&] { ran = true; });
    CHECK(Vkm::Test::countInLog("addTask after shutdownPool; the task is dropped") == 1);
    CHECK(!runQueued());
    CHECK(!ran.load());
}

TEST("queuing and running a batch allocates no memory") {
    // Each worker allocates its crash stack as it starts, and that allocation is not the batch's.
    const size_t threads = workerCount() + 1;
    std::atomic<size_t> running{0};
    const auto meet = [&](size_t) {
        running.fetch_add(1);
        WAIT_FOR(running.load() == threads);
    };
    Batch started(meet);
    addBatch(started, threads);
    waitForBatch(started);

    std::atomic<int> sum{0};
    const auto task = [&](size_t i) { sum.fetch_add(static_cast<int>(i)); };
    Batch batch(task);
    addBatch(batch, 64);
    waitForBatch(batch);
    parallelFor(4096, 16, task);

    const uint64_t before = Vkm::Test::allocations();
    for (int round = 0; round < 50; ++round) {
        addBatch(batch, 64);
        waitForBatch(batch);
        parallelFor(4096, 16, task);
    }
    CHECK(Vkm::Test::allocations() == before);
    CHECK(sum.load() == 51 * (2016 + 8386560));
}

TEST("the pool has one worker fewer than the physical cores it may use, and at least one") {
#if !defined(__linux__)
    Vkm::Test::skip("which CPUs a process may run on is set here through Linux's affinity");
#else
    // The CPUs this process may use, each with its core, which is named by the list of CPUs that share it.
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    REQUIRE(sched_getaffinity(0, sizeof(allowed), &allowed) == 0);
    std::vector<std::pair<int, std::string>> cpus;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        const std::string at = "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
        std::ifstream file(at + "/topology/thread_siblings_list");
        std::string siblings;
        if (CPU_ISSET(cpu, &allowed) && std::getline(file, siblings)) cpus.emplace_back(cpu, siblings);
    }
    REQUIRE(!cpus.empty());

    // Runs in a child process limited to the given CPUs and returns the number of workers its pool starts with. With onThread, only the thread that uses the pool first is limited, and not the main thread.
    const auto countOn = [&](const std::vector<int>& given, bool onThread = false) {
        const std::filesystem::path answer = Vkm::Test::scratch() / "count.txt";
        std::filesystem::remove(answer);
        const Vkm::Test::Ended ended = Vkm::Test::inChild([&] {
            const auto ask = [&] {
                cpu_set_t set;
                CPU_ZERO(&set);
                for (const int cpu : given) CPU_SET(cpu, &set);
                if (sched_setaffinity(0, sizeof(set), &set) != 0) return;
                Vkm::Test::writeText(answer, std::to_string(workerCount()));
            };
            if (onThread) std::thread(ask).join();
            else          ask();
        });
        const std::string text = Vkm::Test::readText(answer);
        return ended == Vkm::Test::Ended::Returned && !text.empty() ? std::stoi(text) : -1;
    };

    std::vector<int>      oneEachCore;
    std::vector<int>      firstCore;
    std::set<std::string> seen;
    for (const auto& [cpu, core] : cpus) {
        if (seen.insert(core).second) oneEachCore.push_back(cpu);
        if (core == cpus.front().second) firstCore.push_back(cpu);
    }
    CHECK(countOn({cpus.front().first}) == 1);
    if (oneEachCore.size() >= 3) CHECK(countOn({oneEachCore[0], oneEachCore[1], oneEachCore[2]}) == 2);
    // Two CPUs of one core count as one core.
    if (firstCore.size() >= 2 && oneEachCore.size() >= 2) {
        CHECK(countOn({firstCore[0], firstCore[1], oneEachCore[1]}) == 1);
    }
    const int everyCore = static_cast<int>(std::max<size_t>(oneEachCore.size(), 2) - 1);
    CHECK(countOn(oneEachCore) == everyCore);
    // The main thread's affinity decides the size, whichever thread uses the pool first.
    CHECK(countOn({cpus.front().first}, true) == everyCore);
#endif
}

TEST("a batch runs while its caller does something else, on one CPU too") {
#if !defined(__linux__)
    Vkm::Test::skip("which CPUs a process may run on is set here through Linux's affinity");
#else
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(sched_getcpu(), &one);
    REQUIRE(sched_setaffinity(0, sizeof(one), &one) == 0);
    std::atomic<bool> ran{false};
    const auto task = [&](size_t) { ran = true; };
    Batch batch(task);
    addBatch(batch, 1);
    WAIT_FOR(ran.load());
    waitForBatch(batch);
#endif
}

TEST("work still runs when the system refuses to start the pool's workers") {
#if !defined(__linux__)
    Vkm::Test::skip("a limit on a user's threads is set here through Linux's");
#else
    if (geteuid() == 0) Vkm::Test::skip("the limit on a user's threads holds no root");
    // The child's user is limited to one thread and already has more than one.
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        const rlimit one{1, 1};
        REQUIRE(setrlimit(RLIMIT_NPROC, &one) == 0);
        startPool(2);
        CHECK(workerCount() == 0u);
        std::atomic<int> ran{0};
        parallelFor(4096, 1, [&](size_t) { ++ran; });
        CHECK(ran.load() == 4096);
        // No thread would take a task, so addTask() runs it before it returns. Its throw is logged there.
        bool task = false;
        addTask([&] {
            task = true;
            throw std::runtime_error("the task's own words");
        });
        CHECK(task);
        shutdownPool();
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
    CHECK(Vkm::Test::countInLog("The system starts 0 of the pool's 2 threads") == 1);
    CHECK(Vkm::Test::countInLog("A pool task threw: the task's own words") == 1);
    CHECK(Vkm::Test::countInLog("after shutdownPool") == 0);
#endif
}

TEST("logicalCpuCount() counts the CPUs that the process may run on") {
    CHECK(logicalCpuCount() >= 1u);
#if defined(__linux__)
    // The affinity read is the main thread's, which is this test's thread.
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    REQUIRE(sched_getaffinity(0, sizeof(allowed), &allowed) == 0);
    CHECK(logicalCpuCount() == static_cast<size_t>(CPU_COUNT(&allowed)));
    std::vector<int> cpus;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &allowed)) cpus.push_back(cpu);
    }
    const auto countOn = [](const std::vector<int>& given) {
        cpu_set_t set;
        CPU_ZERO(&set);
        for (const int cpu : given) CPU_SET(cpu, &set);
        return sched_setaffinity(0, sizeof(set), &set) == 0 ? logicalCpuCount() : 0;
    };
    CHECK(countOn({cpus[0]}) == 1u);
    if (cpus.size() >= 2) CHECK(countOn({cpus[0], cpus[1]}) == 2u);
    REQUIRE(sched_setaffinity(0, sizeof(allowed), &allowed) == 0);

    // When another thread is narrowed, the count still follows the main thread.
    size_t onThread = 0;
    std::thread([&] { onThread = countOn({cpus[0]}); }).join();
    CHECK(onThread == static_cast<size_t>(CPU_COUNT(&allowed)));
#elif defined(_WIN32)
    DWORD_PTR allowed = 0;
    DWORD_PTR system  = 0;
    REQUIRE(GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system) != 0);
    REQUIRE(SetProcessAffinityMask(GetCurrentProcess(), allowed & (~allowed + 1)) != 0);
    CHECK(logicalCpuCount() == 1u);
    REQUIRE(SetProcessAffinityMask(GetCurrentProcess(), allowed) != 0);
#endif
}

TEST("startPool() makes a pool with the number of workers it is given") {
    // More workers than the default ever gives.
    const size_t given = logicalCpuCount() + 2;
    startPool(given);
    CHECK(workerCount() == given);
    CHECK(Vkm::Test::countInLog("Thread pool: " + std::to_string(given) + " worker(s)") == 1);
    std::atomic<int> ran{0};
    parallelFor(4096, 1, [&](size_t) { ++ran; });
    CHECK(ran.load() == 4096);
}

TEST("startPool(0) makes a pool whose loops and batches run on their caller, in order, and whose tasks still run") {
    startPool(0);
    CHECK(workerCount() == 0u);
    CHECK(Vkm::Test::countInLog("loops run on their caller") == 1);

    // Heavy items, which a pool with workers would share.
    std::vector<size_t> order;
    std::vector<std::thread::id> threads;
    const auto note = [&](size_t index) {
        order.push_back(index);
        threads.push_back(std::this_thread::get_id());
        std::this_thread::sleep_for(microseconds(50));
    };
    std::vector<size_t> inOrder(300);
    for (size_t i = 0; i < inOrder.size(); ++i) inOrder[i] = i;
    const std::vector<std::thread::id> caller(300, std::this_thread::get_id());
    parallelFor(300, note);
    CHECK(order == inOrder);
    CHECK(threads == caller);

    order.clear();
    threads.clear();
    parallelFor(300, 1, note);
    CHECK(order == inOrder);
    CHECK(threads == caller);

    order.clear();
    threads.clear();
    Batch batch(note);
    addBatch(batch, 300);
    bool taken = true;
    std::thread([&] { taken = runQueued(); }).join();
    CHECK(!taken);
    waitForBatch(batch);
    CHECK(order == inOrder);
    CHECK(threads == caller);

    std::atomic<bool> ran{false};
    std::thread::id ranOn;
    addTask([&] {
        ranOn = std::this_thread::get_id();
        ran   = true;
    });
    WAIT_FOR(ran.load());
    CHECK(ranOn != std::this_thread::get_id());
}

TEST("startPool() is refused once the pool exists or has been shut down") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    // The pool belongs to the process, so each case runs in a child of its own, which first uses the pool or ends it.
    for (const bool ended : {false, true}) {
        const Vkm::Test::Ended how = Vkm::Test::inChild([ended] {
            if (ended) shutdownPool();
            const size_t before = workerCount();
            startPool(before + 2);
            if (workerCount() != before) std::_Exit(4);
        });
        CHECK(how == (Vkm::Log::ASSERTS ? Vkm::Test::Ended::Stopped : Vkm::Test::Ended::Returned));
    }
    if (!Vkm::Log::ASSERTS) CHECK(Vkm::Test::countInLog("startPool once the pool is made or shut down") == 2);
#endif
}

TEST("shutdownPool() says at once how many workers it waits for") {
    workers();
    std::atomic<bool> started{false};
    std::atomic<bool> released{false};
    addTask([&] {
        started = true;
        WAIT_FOR(released.load());
    });
    WAIT_FOR(started.load());
    WAIT_FOR(sleepingWorkers() == workerCount() - 1);

    std::thread releaser([&] {
        WAIT_FOR(Vkm::Test::countInLog("waits for 1 worker(s) still at work") == 1);
        released = true;
    });
    shutdownPool();
    releaser.join();
    shutdownPool();
    CHECK(Vkm::Test::countInLog("still at work") == 1);
    CHECK(workerCount() == 0);
}

TEST("shutdownPool() is refused on one of the pool's own threads") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    // The child makes the pool itself, because a fork copies no thread of its parent.
    const auto ended = Vkm::Test::inChild([] {
        std::atomic<bool> done{false};
        addTask([&] {
            shutdownPool();
            done = true;
        });
        WAIT_FOR(done.load());
    });
    if (Vkm::Log::ASSERTS) {
        CHECK(ended == Vkm::Test::Ended::Stopped);
    } else {
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::countInLog("shutdownPool called from a pool's own thread") == 1);
    }
#endif
}

TEST("a batch is refused when it is queued again before it was waited for") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const auto ended = Vkm::Test::inChild([] {
        std::atomic<bool> go{false};
        const auto spin = [&](size_t) {
            while (!go) std::this_thread::yield();
        };
        Batch batch(spin);
        addBatch(batch, 4);
        addBatch(batch, 4);
        go = true;
        waitForBatch(batch);
    });
    if (Vkm::Log::ASSERTS) {
        CHECK(ended == Vkm::Test::Ended::Stopped);
    } else {
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::countInLog("a batch queued again before it was waited for") == 1);
    }
#endif
}
