#pragma once

#include <chrono>
#include <thread>

/// Wait, a millisecond at a time and @p seconds at most, until @p done says so; whether it did.
template<typename Done>
bool within(Done done, int seconds = 10) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!done() && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}
