#pragma once

#include "engine/camera/view.hpp"

namespace maha::modules { class ModuleHost; }
namespace maha::movement { class CharacterMotor; }

namespace maha::camera {

inline constexpr auto first_person_module = "maha.camera.first_person";
inline constexpr auto first_person_service = "camera.strategy.first_person";

struct FirstPersonSettings {
    double eye_height_m{1.62};
    PerspectiveLens lens;
};

struct OwnerHeadVisibility {
    kernel::Handle target;
    std::uint64_t view_id;
    bool hide_head_for_owner;
    bool show_head_in_world;
    bool cast_head_shadow;
};

struct FirstPersonView {
    CameraView view;
    OwnerHeadVisibility visibility;
};

kernel::Result<FirstPersonView> make_first_person_view(
    const modules::ModuleHost& host, const movement::CharacterMotor& motor, kernel::Handle target,
    const contracts::LookIntent& look, const FirstPersonSettings& settings, std::uint64_t view_id,
    std::uint32_t width, std::uint32_t height);

}
