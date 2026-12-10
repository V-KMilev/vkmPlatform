// The thread pool: parallelFor, batches and background tasks.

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

#include "vkm_platform/threading/thread_pool.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

#include "tests/within.h"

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

size_t workers() {
    if (workerCount() == 0) Vkm::Test::skip("the pool has no workers on this machine");
    return workerCount();
}

} // namespace

TEST("parallelFor runs every index exactly once, from none to many, across the grain's edges") {
    int wrong = 0;
    const size_t counts[] = {0, 1, 2, 7, 8, 9, 15, 16, 17, 63, 64, 65, 1000, 2047, 2048, 5000};
    for (const size_t count : counts) {
        for (const size_t grain : {0u, 1u, 8u, 16u, 5000u}) {
            std::vector<std::atomic<int>> runs(count);
            parallelFor(count, grain, [&](size_t i) { runs[i].fetch_add(1); });
            for (const std::atomic<int>& run : runs) wrong += run.load() != 1;
        }
        std::vector<std::atomic<int>> runs(count);
        parallelFor(count, [&](size_t i) { runs[i].fetch_add(1); });
        for (const std::atomic<int>& run : runs) wrong += run.load() != 1;
    }
    CHECK(wrong == 0);
}

TEST("batches queued from several threads at once, round after round, each run every index once") {
    // The slots are filled again as fast as they free, so a worker late to one claims from the run after.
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
    // A slot is freed once its batch is waited for, so four callers never run out of the pool's.
    CHECK(Vkm::Test::countInLog("has no slot") == 0);
}

TEST("a batch wakes every worker, so its indices run side by side") {
    const size_t threads = workers() + 1;
    // Asleep by now, so only the batch's wake reaches them.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // Each index waits for one on every thread: all are met only where every worker woke.
    std::atomic<size_t> running{0};
    std::atomic<size_t> met{0};
    const auto index = [&](size_t) {
        running.fetch_add(1);
        if (within([&] { return running.load() >= threads; }, 5)) met.fetch_add(1);
    };
    Batch batch(index);
    addBatch(batch, threads);
    waitForBatch(batch);
    CHECK(met.load() == threads);
}

TEST("a batch queued with every slot of the pool's held runs on its waiter alone, and is said") {
    // More than the pool's 64 slots, every one queued before any is waited for.
    constexpr size_t BATCHES = 70;
    std::atomic<int> ran{0};
    const auto index = [&](size_t) { ran.fetch_add(1); };
    std::vector<std::unique_ptr<Batch>> batches;
    for (size_t b = 0; b < BATCHES; ++b) {
        batches.push_back(std::make_unique<Batch>(index));
        addBatch(*batches.back(), 10);
    }
    for (const std::unique_ptr<Batch>& batch : batches) waitForBatch(*batch);
    CHECK(ran.load() == static_cast<int>(BATCHES * 10));
    CHECK(Vkm::Test::countInLog("has no slot") == static_cast<int>(BATCHES - 64));
}

TEST("from a worker, parallelFor runs the whole range on that worker") {
    workers();
    std::atomic<bool>            done{false};
    std::mutex                   mutex;
    std::vector<std::thread::id> threads;
    std::thread::id              worker;
    addTask([&] {
        worker = std::this_thread::get_id();
        // Each index long enough that an idle worker would wake and claim some, were the range shared.
        parallelFor(500, 1, [&](size_t) {
            std::this_thread::sleep_for(std::chrono::microseconds(100));
            std::lock_guard<std::mutex> lock(mutex);
            threads.push_back(std::this_thread::get_id());
        });
        done = true;
    });
    REQUIRE(within([&] { return done.load(); }));
    CHECK(threads.size() == 500u);
    int elsewhere = 0;
    for (const std::thread::id id : threads) elsewhere += id != worker;
    CHECK(elsewhere == 0);
    CHECK(worker != std::this_thread::get_id());
}

TEST("a throw in parallelFor reaches its caller once every other chunk has run") {
    std::atomic<int> ran{0};
    std::string      caught;
    try {
        // An index a chunk: a throw ends its own chunk alone.
        parallelFor(4000, 1, [&](size_t i) {
            ran.fetch_add(1);
            if (i == 2357) throw std::runtime_error("index 2357");
        });
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "index 2357");
    CHECK(ran.load() == 4000);

    // The caller's own chunk throwing waits for the queued ones too, and the pool is whole after.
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

TEST("a throw parallelFor does not rethrow, as another is rethrown, is logged") {
    // The caller's own chunk and a queued one: the caller's propagates.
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

    // Two queued chunks, the higher throwing first: the lower's propagates.
    caught.clear();
    std::atomic<bool> higherThrew{false};
    try {
        parallelFor(4000, 1, [&](size_t i) {
            if (i == 2003) {
                higherThrew = true;
                throw std::runtime_error("index 2003");
            }
            if (i == 1002) {
                within([&] { return higherThrew.load(); });
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                throw std::runtime_error("index 1002");
            }
        });
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "index 1002");
    CHECK(Vkm::Test::logText().find("index 2003") != std::string::npos);

    // From a worker, whose waiter runs every chunk: the lower's propagates there too.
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
    REQUIRE(within([&] { return done.load(); }));
    CHECK(caught == "index 1002");
}

TEST("a batch is waited for alone: with every worker held by background tasks, its caller runs it whole") {
    workers();
    std::atomic<size_t> held{0};
    std::atomic<size_t> finished{0};
    std::atomic<bool>   release{false};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&] {
            held.fetch_add(1);
            within([&] { return release.load(); }, 60);
            finished.fetch_add(1);
        });
    }
    REQUIRE(within([&] { return held.load() == workerCount(); }));

    std::atomic<int>  ran{0};
    std::atomic<bool> done{false};
    std::thread       caller([&] {
        parallelFor(1000, 1, [&](size_t) { ran.fetch_add(1); });
        done = true;
    });
    CHECK(within([&] { return done.load(); }));
    CHECK(ran.load() == 1000);
    CHECK(finished.load() == 0u);
    release = true;
    caller.join();
    CHECK(within([&] { return finished.load() == workerCount(); }));
}

TEST("a batch is taken before a background task queued ahead of it") {
    workers();

    // Every worker held, then one let go: what it takes next is the order.
    std::atomic<size_t> held{0};
    std::atomic<size_t> gate{0};
    std::atomic<size_t> finished{0};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&, i] {
            held.fetch_add(1);
            within([&] { return gate.load() > i; });
            finished.fetch_add(1);
        });
    }
    REQUIRE(within([&] { return held.load() == workerCount(); }));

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
    REQUIRE(within([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return order.size() == 2u;
    }));
    CHECK(order == std::vector<std::string>{"batch", "task"});
    gate = workerCount();
    waitForBatch(batch);
    // The held tasks read this test's locals: all let go before it returns.
    REQUIRE(within([&] { return finished.load() == workerCount(); }));
}

TEST("runQueued runs what is queued on its caller, a batch's index before a task and the oldest task first, then says nothing is left") {
    workers();

    // Every worker held, so what is queued waits for the caller.
    std::atomic<size_t> held{0};
    std::atomic<bool>   release{false};
    std::atomic<size_t> finished{0};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&] {
            held.fetch_add(1);
            within([&] { return release.load(); }, 60);
            finished.fetch_add(1);
        });
    }
    REQUIRE(within([&] { return held.load() == workerCount(); }));

    // Only this thread runs them, so the notes need no lock.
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
    // The held tasks read this test's locals: all let go before it returns.
    REQUIRE(within([&] { return finished.load() == workerCount(); }));
}

TEST("a background task's throw is caught and logged by its worker, which goes on") {
    workers();
    addTask([] { throw std::runtime_error("the task's own words"); });
    std::atomic<bool> later{false};
    addTask([&] { later = true; });
    CHECK(within([&] { return later.load(); }));
    CHECK(within([] {
        return Vkm::Test::logText().find("A pool task threw: the task's own words") != std::string::npos;
    }));
}

TEST("a task may be move-only, and a packaged task's future holds what it gave or threw") {
    workers();
    std::atomic<int> seen{0};
    addTask([owned = std::make_unique<int>(41), &seen] { seen = *owned + 1; });

    std::packaged_task<int()> gives([] { return 42; });
    std::future<int> given = gives.get_future();
    addTask(std::move(gives));
    std::packaged_task<int()> throws([]() -> int { throw std::runtime_error("its own words"); });
    std::future<int> thrown = throws.get_future();
    addTask(std::move(throws));

    REQUIRE(given.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK(given.get() == 42);
    REQUIRE(thrown.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    std::string caught;
    try {
        static_cast<void>(thrown.get());
    } catch (const std::runtime_error& e) {
        caught = e.what();
    }
    CHECK(caught == "its own words");
    CHECK(within([&] { return seen.load() == 42; }));
    // Its future took the throw, so the worker has none to say.
    CHECK(Vkm::Test::logText().find("threw") == std::string::npos);
}

TEST("parallelFor on a thread of its own runs every index, though the pool shuts down as it runs") {
    workers();

    // Every worker held until shutdownPool() has begun, so none claims an index on its way out.
    std::atomic<size_t> held{0};
    std::atomic<bool>   release{false};
    for (size_t i = 0; i < workerCount(); ++i) {
        addTask([&] {
            held.fetch_add(1);
            within([&] { return release.load(); });
        });
    }
    REQUIRE(within([&] { return held.load() == workerCount(); }));

    std::atomic<bool> inChunk{false};
    std::atomic<bool> stopped{false};
    std::atomic<int>  ran{0};
    std::thread       caller([&] {
        parallelFor(1000, 1, [&](size_t i) {
            // Index 0 is the caller's own chunk, which spans the shutdown.
            if (i == 0) {
                inChunk = true;
                within([&] { return stopped.load(); });
            }
            ran.fetch_add(1);
        });
    });
    CHECK(within([&] { return inChunk.load(); }));

    std::thread stopper([] { shutdownPool(); });
    // shutdownPool() has begun once a task is refused.
    CHECK(within([&] {
        addTask([] {});
        return Vkm::Test::logText().find("addTask after shutdown") != std::string::npos;
    }));
    release = true;
    stopper.join();
    stopped = true;
    caller.join();
    CHECK(ran.load() == 1000);
}

TEST("shutting down a pool never used starts none, and the work after it runs on its caller") {
    shutdownPool();
    CHECK(Vkm::Test::countInLog("Thread pool") == 0);

    CHECK(workerCount() == 0u);
    const std::thread::id caller = std::this_thread::get_id();
    std::atomic<int> elsewhere{0};
    parallelFor(4096, 1, [&](size_t) { elsewhere += std::this_thread::get_id() != caller; });
    CHECK(elsewhere.load() == 0);
    std::atomic<bool> ran{false};
    addTask([&] { ran = true; });
    CHECK(!ran.load());
    CHECK(Vkm::Test::countInLog("addTask after shutdownPool; the task is dropped") == 1);
}

TEST("the worker count may be asked on one thread while another shuts the pool down, and falls to zero") {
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
    CHECK(within([&] { return asking.load(); }));
    shutdownPool();
    stopped = true;
    asker.join();
    CHECK(wrong.load() == 0);
    CHECK(workerCount() == 0u);
}

TEST("a task shutdown drops is destroyed outside the pool's lock, so what it holds may call the pool") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        // A deadlock ends the child here rather than hang the suite.
        alarm(10);
        std::atomic<bool>   release{false};
        std::atomic<size_t> held{0};
        for (size_t i = 0; i < workerCount(); ++i) {
            addTask([&] {
                ++held;
                while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            });
        }
        while (held < workerCount()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::atomic<bool> called{false};
        {
            // Queued behind the held workers, so shutdown drops it, and the last copy of this runs what is queued, which takes the pool's lock.
            const std::shared_ptr<void> calls(nullptr, [&](void*) {
                runQueued();
                called = true;
            });
            addTask([calls] {});
        }
        std::thread stopper([] { shutdownPool(); });
        // shutdownPool() has begun once a task is refused.
        while (Vkm::Test::logText().find("addTask after shutdown") == std::string::npos) {
            addTask([] {});
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        release = true;
        stopper.join();
        CHECK(called.load());
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
#endif
}

TEST("after shutdown, parallelFor and a batch run on their caller alone and a background task is refused") {
    shutdownPool();
    shutdownPool();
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
    CHECK(Vkm::Test::logText().find("addTask after shutdown") != std::string::npos);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!ran.load());
}

TEST("a batch queued and waited for allocates nothing") {
    // Every worker started first: each makes its crash stack as it starts, which is the worker's, not a batch's.
    const size_t threads = workerCount() + 1;
    std::atomic<size_t> running{0};
    std::atomic<size_t> met{0};
    const auto meet = [&](size_t) {
        running.fetch_add(1);
        if (within([&] { return running.load() >= threads; }, 5)) met.fetch_add(1);
    };
    Batch started(meet);
    addBatch(started, threads);
    waitForBatch(started);
    REQUIRE(met.load() == threads);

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

TEST("the default worker count is one fewer than the physical cores the process may run on, and one at least") {
#if !defined(__linux__)
    Vkm::Test::skip("which CPUs a process may run on is set here through Linux's affinity");
#else
    // The CPUs this process may use, each with its core as the system lists it: the siblings sharing it.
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

    // In a child of its own each, held to the CPUs given, or a thread of it first using the pool so: what it would start the pool with.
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
    // Two CPUs of one core are one core.
    if (firstCore.size() >= 2 && oneEachCore.size() >= 2) {
        CHECK(countOn({firstCore[0], firstCore[1], oneEachCore[1]}) == 1);
    }
    const int everyCore = static_cast<int>(std::max<size_t>(oneEachCore.size(), 2) - 1);
    CHECK(countOn(oneEachCore) == everyCore);
    // The main thread's affinity sizes it, whichever thread first uses it.
    CHECK(countOn({cpus.front().first}, true) == everyCore);
#endif
}

TEST("a pool whose workers the system will not start runs a batch on its waiter and a task in runQueued, and says so") {
#if !defined(__linux__)
    Vkm::Test::skip("a limit on a user's threads is set here through Linux's");
#else
    if (geteuid() == 0) Vkm::Test::skip("the limit on a user's threads holds no root");
    // In a child of its own, its user held to one thread, which the user is past already: none starts.
    const Vkm::Test::Ended ended = Vkm::Test::inChild([] {
        const rlimit one{1, 1};
        REQUIRE(setrlimit(RLIMIT_NPROC, &one) == 0);
        startPool(2);
        CHECK(workerCount() == 0u);
        std::atomic<int> ran{0};
        parallelFor(4096, 1, [&](size_t) { ++ran; });
        CHECK(ran.load() == 4096);
        bool task = false;
        addTask([&] { task = true; });
        CHECK(runQueued());
        CHECK(task);
        // Waits on none of the workers that did not start.
        shutdownPool();
    });
    CHECK(ended == Vkm::Test::Ended::Returned);
    CHECK(Vkm::Test::countInLog("The system starts 0 of the pool's 2 workers") == 1);
    CHECK(Vkm::Test::countInLog("after shutdownPool") == 0);
#endif
}

TEST("logicalCpuCount counts the logical CPUs the process may run on, one at least") {
    CHECK(logicalCpuCount() >= 1u);
#if defined(__linux__)
    // The main thread's affinity is the one read, this test's thread's: narrowed here, the count narrows.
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

    // Another thread narrowed counts the main thread's all the same.
    size_t onThread = 0;
    std::thread([&] { onThread = countOn({cpus[0]}); }).join();
    CHECK(onThread == static_cast<size_t>(CPU_COUNT(&allowed)));
#elif defined(_WIN32)
    // Narrowed to its lowest processor, the process counts one.
    DWORD_PTR allowed = 0;
    DWORD_PTR system  = 0;
    REQUIRE(GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system) != 0);
    REQUIRE(SetProcessAffinityMask(GetCurrentProcess(), allowed & (~allowed + 1)) != 0);
    CHECK(logicalCpuCount() == 1u);
    REQUIRE(SetProcessAffinityMask(GetCurrentProcess(), allowed) != 0);
#endif
}

TEST("startPool makes the pool with the workers it is given") {
    // More than the default starts on any machine, a worker fewer than the cores.
    const size_t given = logicalCpuCount() + 2;
    startPool(given);
    CHECK(workerCount() == given);
    CHECK(Vkm::Test::countInLog("Thread pool: " + std::to_string(given) + " worker(s)") == 1);
    std::atomic<int> ran{0};
    parallelFor(4096, 1, [&](size_t) { ++ran; });
    CHECK(ran.load() == 4096);
}

TEST("startPool given no worker makes the pool with one, so a task runs though no thread calls runQueued") {
    startPool(0);
    CHECK(workerCount() == 1u);
    std::atomic<bool> ran{false};
    addTask([&] { ran = true; });
    CHECK(within([&] { return ran.load(); }));
}

TEST("startPool once the pool is made, or after shutdownPool, stops the program, or without asserts is refused and said") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    // Each in a child of its own, as the pool is the process's: the pool there is made by its first use, or ended.
    const auto late = [](bool ended) {
        return Vkm::Test::inChild([ended] {
            if (ended) shutdownPool();
            const size_t before = workerCount();
            startPool(before + 2);
            if (workerCount() != before) std::_Exit(4);
        });
    };
    for (const bool ended : {false, true}) {
        const Vkm::Test::Ended how = late(ended);
        if (Vkm::Log::ASSERTS) {
            CHECK(how == Vkm::Test::Ended::Stopped);
        } else {
            CHECK(how == Vkm::Test::Ended::Returned);
        }
    }
    if (!Vkm::Log::ASSERTS) {
        CHECK(Vkm::Test::countInLog("startPool once the pool is made or shut down") == 2);
    }
#endif
}

TEST("shutdownPool says once that it waits for a worker still at work, and waits for it") {
    workers();
    std::atomic<bool> started{false};
    std::atomic<bool> released{false};
    addTask([&] {
        started = true;
        while (!released) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    REQUIRE(within([&] { return started.load(); }));

    // Lets the task end once the wait is said, or after ten seconds without it.
    std::thread releaser([&] {
        within([] { return Vkm::Test::countInLog("still at work") > 0; });
        released = true;
    });
    shutdownPool();
    releaser.join();
    CHECK(Vkm::Test::countInLog("still at work") == 1);
    CHECK(workerCount() == 0);
}

TEST("shutdownPool from a pool's own thread stops the program, or without asserts is refused and said") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    // The pool made in the child: a fork takes no thread of the parent's.
    const auto ended = Vkm::Test::inChild([] {
        alarm(10);  // A worker that waits for itself never returns.
        std::atomic<bool> done{false};
        addTask([&] {
            shutdownPool();
            done = true;
        });
        while (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    if (Vkm::Log::ASSERTS) {
        CHECK(ended == Vkm::Test::Ended::Stopped);
    } else {
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::countInLog("shutdownPool called from a pool's own thread") == 1);
    }
#endif
}

TEST("a batch queued again before it was waited for stops the program, or without asserts is refused and said") {
#if defined(_WIN32)
    Vkm::Test::skip("a child process here needs fork");
#else
    const auto ended = Vkm::Test::inChild([] {
        alarm(10);  // A pool the second queuing broke may never finish the batch.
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
