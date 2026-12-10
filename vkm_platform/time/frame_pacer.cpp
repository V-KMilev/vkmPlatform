#define VKM_LOG_CATEGORY "FRAME"

#include "vkm_platform/time/frame_pacer.h"

#include <thread>

#include "vkm_log/logger.h"

#include "vkm_platform/windows_api.h"

// After the Windows headers' one way in, which it needs first.
#if defined(_WIN32)
    #include <timeapi.h>
#endif

namespace Vkm::Platform {

namespace {

constexpr auto SPUN = std::chrono::milliseconds(1);  ///< The end of a frame's wait, spun rather than slept, as a sleep wakes late: by up to a tick of the 1 ms period the pacer asks Windows for, and by far less on Linux.

} // namespace

FramePacer::FramePacer() {
#if defined(_WIN32)
    timeBeginPeriod(1);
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
    timeEndPeriod(1);
#endif
}

void FramePacer::setRate(int rate) {
    rate = rate > 0 ? rate : 0;
    if (rate == m_rate) return;
    m_rate = rate;
    if (rate > 0) LOG_INFO("Frames held to %d a second", rate);
    else          LOG_INFO("Frames run as fast as they come");
}

void FramePacer::wait() {
    using namespace std::chrono;

    if (m_rate == 0) {
        m_deadline.reset();
        return;
    }

    const auto period = duration_cast<steady_clock::duration>(
        duration<double>(1.0 / static_cast<double>(m_rate))
    );
    const auto now = steady_clock::now();

    // Paced from the last deadline, and from now for the first frame and after an overrun: docs/how-it-works.md, The frame pacer, says why.
    if (!m_deadline || now >= *m_deadline + period) {
        m_deadline = now;
        return;
    }
    const steady_clock::time_point targetEnd = *m_deadline + period;
    m_deadline = targetEnd;

    const auto toSleep = targetEnd - now - SPUN;
    if (toSleep > steady_clock::duration::zero()) sleepFor(toSleep);

    while (steady_clock::now() < targetEnd) {
        std::this_thread::yield();
    }
}

void FramePacer::sleepFor(std::chrono::steady_clock::duration span) {
#if defined(_WIN32)
    if (m_timer) {
        // Negative is relative, in 100 ns units.
        LARGE_INTEGER due;
        due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(span).count() / 100;
        if (SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(m_timer, INFINITE);
            return;
        }
        // Said once: the frames sleep without it from here.
        LOG_WARNING("The timer refused a sleep (error %lu): a paced frame may wake late", GetLastError());
        CloseHandle(m_timer);
        m_timer = nullptr;
    }
#endif
    std::this_thread::sleep_for(span);
}

} // namespace Vkm::Platform
