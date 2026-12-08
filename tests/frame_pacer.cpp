// The frame pacer: frames held to its rate, or run as they come.

#include <chrono>
#include <sstream>
#include <string>
#include <thread>

#include "vkm_log/log_file.h"

#include "vkm_platform/time/frame_pacer.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

using Vkm::Platform::FramePacer;

namespace {

using Clock = std::chrono::steady_clock;

Clock::duration framesTake(FramePacer& pacer, int frames) {
    const Clock::time_point start = Clock::now();
    for (int i = 0; i < frames; ++i) pacer.wait();
    return Clock::now() - start;
}

} // namespace

TEST("a pacer holds each frame to its rate, and 0 runs them as they come") {
    using std::chrono::milliseconds;
    FramePacer pacer;
    pacer.setRate(100);
    CHECK(pacer.rate() == 100);
    // Twenty frames at 100 a second: never sooner than the nineteen gaps between them, and late only by what the machine's scheduler adds.
    const Clock::duration paced = framesTake(pacer, 20);
    CHECK(paced >= milliseconds(190));
    CHECK(paced < milliseconds(2000));

    pacer.setRate(0);
    CHECK(pacer.rate() == 0);
    CHECK(framesTake(pacer, 20) < milliseconds(50));
    pacer.setRate(-30);
    CHECK(pacer.rate() == 0);
}

TEST("a paced frame's work comes out of its period, not on top of it") {
    using std::chrono::milliseconds;
    FramePacer pacer;
    pacer.setRate(50);
    // Twenty frames at 50 a second, each working 10 ms: paced from the last deadline, about 10 ms and nineteen gaps of 20; from each frame's end, gaps of 30.
    const Clock::time_point start = Clock::now();
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(milliseconds(10));
        pacer.wait();
    }
    CHECK(Clock::now() - start < milliseconds(480));
}

TEST("a paced frame that overran starts the pace again, not paid back with short frames") {
    using std::chrono::milliseconds;
    FramePacer pacer;
    pacer.setRate(100);
    pacer.wait();
    std::this_thread::sleep_for(milliseconds(100));
    // The overrun's frame ends at once, the pace begun again from it, and five frames of 10 ms follow: never sooner than 50 ms, where a pace kept from before it would owe ten frames at once.
    CHECK(framesTake(pacer, 6) >= milliseconds(50));
}

TEST("a change of rate is logged once, with VKM-PLATFORM and its category") {
    FramePacer pacer;
    pacer.setRate(144);
    pacer.setRate(144);
    pacer.setRate(0);

    std::istringstream log(Vkm::Test::logText());
    int lines = 0;
    for (std::string text; std::getline(log, text);) {
        const auto line = Vkm::Log::parseLine(text);
        REQUIRE(line.has_value());
        if (line->category != "FRAME") continue;
        ++lines;
        CHECK(line->suffix == "VKM-PLATFORM");
    }
    CHECK(lines == 2);
    CHECK(Vkm::Test::countInLog("Frames held to 144 a second") == 1);
}
