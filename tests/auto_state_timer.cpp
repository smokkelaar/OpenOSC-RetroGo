#include "retrogo/auto_state_timer.hpp"
#include <cassert>
#include <cstdio>

int main() {
    using retrogo::AutoStateTimer;
    static_assert(AutoStateTimer::DefaultMinutes == 5);
    static_assert(AutoStateTimer::valid(0) && AutoStateTimer::valid(1) &&
                  AutoStateTimer::valid(5) && AutoStateTimer::valid(15));
    static_assert(!AutoStateTimer::valid(2) && !AutoStateTimer::valid(255));
    AutoStateTimer timer;
    // Board tick wraps during play. Long pauses and several short play
    // sessions together still produce a snapshot at precisely one minute.
    const uint32_t started = UINT32_MAX - 1000;
    timer.reset(started);
    assert(!timer.due(started + 20000, 1));
    timer.resume(started + 3600000);
    assert(!timer.due(started + 3639999, 1));
    assert(timer.due(started + 3640000, 1));
    // The writer is still finishing a cartridge save; due remains latched.
    assert(timer.due(started + 3640100, 1));
    timer.reset(started + 3640100);
    assert(!timer.due(started + 3640101, 1));
    // Changing interval / deleting or loading a state restarts its interval.
    timer.reset(100);
    assert(!timer.due(300099, 5));
    assert(timer.due(300100, 5));
    timer.reset(300100);
    assert(!timer.due(1300100, 0));
    timer.reset(1300100);
    assert(!timer.due(2200099, 15));
    assert(timer.due(2200100, 15));
    std::puts("Automatic state timer: intervals, pause, tick wrap, pending writer and restart OK");
}
