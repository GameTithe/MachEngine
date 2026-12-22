#pragma once

#include "engine/kernel/fixed_clock.hpp"

#include <chrono>
#include <string_view>

namespace maha::runtime {

struct FrameRate {
    unsigned fps{60};

    static FrameRate parse(std::wstring_view option)
    {
        if (option == L"144") return {144};
        if (option == L"0") return {0};
        return {};
    }

    bool interpolate() const { return !fps || fps > kernel::FixedClock::ticks_per_second; }
    std::chrono::nanoseconds interval() const
    {
        return std::chrono::nanoseconds(fps ? (1'000'000'000 + fps - 1) / fps : 0);
    }
};

}
