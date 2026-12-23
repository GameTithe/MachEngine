#pragma once

#include "engine/kernel/kernel.hpp"

#include <chrono>
#include <limits>

namespace maha::kernel {

class FixedClock {
public:
    static constexpr unsigned ticks_per_second = 60;

    Result<std::uint64_t> advance(std::chrono::nanoseconds elapsed)
    {
        if (elapsed.count() < 0) {
            return std::unexpected(Diagnostic{"E_TICK", "Time cannot run backwards", {}});
        }
        constexpr std::uint64_t second = 1'000'000'000;
        const auto nanoseconds = static_cast<std::uint64_t>(elapsed.count());
        const auto parts = remainder_ + (nanoseconds % second) * ticks_per_second;
        const auto steps = (nanoseconds / second) * ticks_per_second + parts / second;
        if (auto applied = step(steps); !applied) return std::unexpected(applied.error());
        remainder_ = parts % second;
        return steps;
    }

    Result<void> step(std::uint64_t steps)
    {
        if (steps > std::numeric_limits<std::uint64_t>::max() - ticks_) {
            return std::unexpected(Diagnostic{"E_TICK", "Tick counter overflow", {}});
        }
        ticks_ += steps;
        return {};
    }

    std::uint64_t ticks() const { return ticks_; }
    double fraction() const { return static_cast<double>(remainder_) / 1'000'000'000; }
private:
    std::uint64_t ticks_{};
    std::uint64_t remainder_{};
};

}
