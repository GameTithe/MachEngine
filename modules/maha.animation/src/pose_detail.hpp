#pragma once

#include "engine/contracts/animation_pose.hpp"

namespace maha::animation::detail {

bool finite_affine(const kernel::Mat4& matrix);
kernel::Result<kernel::Mat4> compose(const kernel::Transform& transform);
kernel::Diagnostic diagnostic(std::string code, std::string message, std::string path = {});

}
