#pragma once

#include <span>
#include <string_view>
#include <vector>

namespace maha::script {

struct NumberRule {
    // Each group of keys.size() finite values is a new, read-only frame.
    // The whole batch fails with std::invalid_argument if any result is invalid.
    static std::vector<double> evaluate(std::string_view source, std::span<const std::string_view> keys,
        std::span<const double> rows, double min_result, double max_result);
};

} // namespace maha::script
