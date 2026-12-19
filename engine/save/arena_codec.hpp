#pragma once

#include "engine/save/slot.hpp"

#include <string_view>

namespace maha::save::detail {

std::string encode(const Build& build, const arena::Checkpoint& state);
Result decode(const Build& build, std::string_view bytes);

}
