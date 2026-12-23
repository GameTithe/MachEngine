#pragma once

#include "engine/kernel/fixed_clock.hpp"

#include <chrono>
#include <optional>
#include <utility>
#include <string_view>

namespace maha::runtime {

class PendingResize {
    using Clock = std::chrono::steady_clock;
    using Extent = std::pair<unsigned, unsigned>;
    std::optional<Extent> pending_;
    Clock::time_point due_{};

public:
    void request(unsigned width, unsigned height, Clock::time_point now, bool defer)
    {
        const Extent size{width, height};
        if (pending_ == size && defer) return;
        pending_ = size;
        // DXGI stretches the existing image while the user drags a panel boundary.
        due_ = now;
        if (defer && width && height) due_ += std::chrono::milliseconds(150);
    }

    std::optional<Extent> take(Clock::time_point now)
    {
        if (!pending_ || now < due_) return {};
        return std::exchange(pending_, {});
    }
};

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
