#define VKM_LOG_CATEGORY "FRAME"

#include "vkm_platform/time/frame_pacer.h"

#include <thread>

#include "vkm_log/logger.h"

#include "vkm_platform/windows_api.h"

// timeapi.h needs the Windows headers first.
#if defined(_WIN32)
    #include <timeapi.h>
#endif

namespace Vkm::Platform {

namespace {

constexpr std::chrono::milliseconds TICK{1};  ///< The scheduler tick asked of Windows, the finest that it takes. A sleep wakes late by up to a tick, so a wait's last one is spun.

} // namespace

std::chrono::steady_clock::time_point Detail::FramePace::next(
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::duration period
) {
    // The pace starts at now for the first frame and after an overrun (docs/how-it-works.md, "The frame pacer").
    const bool held = m_deadline && now < *m_deadline + period;
    m_deadline = held ? *m_deadline + period : now;
    return *m_deadline;
}

FramePacer::FramePacer() {
#if defined(_WIN32)
    timeBeginPeriod(static_cast<UINT>(TICK.count()));
    m_timer = CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS
    );
    if (!m_timer) {
        LOG_WARNING("No high-resolution timer (error %lu): a paced frame may wake late", GetLastError());
    }
#endif
}

FramePacer::~FramePacer() {
#if defined(_WIN32)
    if (m_timer) CloseHandle(m_timer);
    timeEndPeriod(static_cast<UINT>(TICK.count()));
#endif
}

void FramePacer::setRate(int rate) {
    rate = rate > 0 ? rate : 0;
    if (rate == m_rate) return;
    m_rate = rate;
    if (rate > 0) LOG_DEBUG("Frames held to %d a second", rate);
    else          LOG_DEBUG("Frames run as fast as they come");
}

void FramePacer::wait() {
    using namespace std::chrono;

    if (m_rate == 0) {
        m_pace = {};
        return;
    }

    const auto period = duration_cast<steady_clock::duration>(
        duration<double>(1.0 / static_cast<double>(m_rate))
    );
    sleepUntil(m_pace.next(steady_clock::now(), period));
}

void FramePacer::sleepUntil(std::chrono::steady_clock::time_point end) {
    using std::chrono::steady_clock;

    const steady_clock::time_point now = steady_clock::now();
    if (now >= end) return;

    const steady_clock::duration toSleep = end - now - TICK;
    if (toSleep > steady_clock::duration::zero()) sleepFor(toSleep);

    while (steady_clock::now() < end) {
        std::this_thread::yield();
    }
}

void FramePacer::sleepFor(std::chrono::steady_clock::duration span) {
#if defined(_WIN32)
    if (m_timer) {
        // A negative time is relative. The unit is 100 ns.
        LARGE_INTEGER due;
        due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(span).count() / 100;
        if (SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(m_timer, INFINITE);
            return;
        }
        // Closed here, so the warning is logged once and later sleeps do without the timer.
        LOG_WARNING("The timer refused a sleep (error %lu): a paced frame may wake late", GetLastError());
        CloseHandle(m_timer);
        m_timer = nullptr;
    }
#endif
    std::this_thread::sleep_for(span);
}

} // namespace Vkm::Platform
