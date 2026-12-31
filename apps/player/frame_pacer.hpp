#pragma once

#include "apps/player/frame_timing.hpp"

#include <windows.h>
#include <memory>
#include <thread>

namespace maha::runtime {

// Wait before polling input. Carry short overshoots forward without replaying missed frames.
class FramePacer {
    using Clock = std::chrono::steady_clock;
    std::chrono::nanoseconds interval_;
    Clock::time_point deadline_;
    std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, CloseHandle};
public:
    explicit FramePacer(FrameRate rate) : interval_(rate.interval())
    {
        if (interval_.count()) timer_.reset(CreateWaitableTimerExW(nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE));
        deadline_ = Clock::now();
    }

    void wait()
    {
        if (!interval_.count()) return;
        auto now = Clock::now();
        while (now < deadline_) {
            LARGE_INTEGER due{};
            due.QuadPart = -std::chrono::ceil<std::chrono::duration<long long, std::ratio<1, 10000000>>>(deadline_ - now).count();
            if (!timer_ || !SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE) ||
                WaitForSingleObject(timer_.get(), INFINITE) != WAIT_OBJECT_0) {
                std::this_thread::sleep_until(deadline_);
            }
            now = Clock::now();
        }
        if (now - deadline_ >= interval_) deadline_ = now;
        deadline_ += interval_;
    }
};

}
