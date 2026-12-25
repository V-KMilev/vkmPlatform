// Tests that the frame pacer holds frames to its rate, or lets them run as they come.

#include <chrono>

#include "vkm_log/log_file.h"

#include "vkm_platform/time/frame_pacer.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

using Vkm::Platform::FramePacer;
using Vkm::Platform::Detail::FramePace;

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

Clock::time_point at(int ms) { return Clock::time_point(milliseconds(ms)); }

Clock::duration framesTake(FramePacer& pacer, int frames) {
    const Clock::time_point start = Clock::now();
    for (int i = 0; i < frames; ++i) pacer.wait();
    return Clock::now() - start;
}

} // namespace

TEST("a frame is due one period after the last one, however long its work took") {
    FramePace pace;
    CHECK(pace.next(at(1000), milliseconds(20)) == at(1000));
    CHECK(pace.next(at(1000), milliseconds(20)) == at(1020));
    CHECK(pace.next(at(1030), milliseconds(20)) == at(1040));
    CHECK(pace.next(at(1059), milliseconds(20)) == at(1060));
    // A new rate also counts from the last deadline.
    CHECK(pace.next(at(1061), milliseconds(5)) == at(1065));
    // The old pace would owe ten frames here and run them all at once.
    CHECK(pace.next(at(1165), milliseconds(10)) == at(1165));
    CHECK(pace.next(at(1166), milliseconds(10)) == at(1175));
}

TEST("a pacer lets no frame go before its time, and at rate 0 it holds none") {
    FramePacer pacer;
    pacer.setRate(100);
    CHECK(pacer.rate() == 100);
    // Twenty frames have nineteen periods of 10 ms between them.
    const auto held = milliseconds(190);
    CHECK(framesTake(pacer, 20) >= held);

    pacer.setRate(0);
    CHECK(pacer.rate() == 0);
    // Held frames never take less, so one run that does shows that these are not held.
    WAIT_FOR(framesTake(pacer, 20) < held);
    pacer.setRate(-30);
    CHECK(pacer.rate() == 0);

    const Clock::time_point end = Clock::now() + milliseconds(30);
    pacer.sleepUntil(end);
    CHECK(Clock::now() >= end);
    // The earliest time a clock can name is also past: the time left until it does not fit in a duration.
    pacer.sleepUntil(end);
    pacer.sleepUntil(Clock::time_point::min());
}
