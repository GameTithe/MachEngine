#pragma once

#include "engine/contracts/animation_pose.hpp"
#include "engine/modules/catalog.hpp"

namespace maha::assets {

struct PlayerMotion {
    std::size_t hand;
    std::array<std::shared_ptr<const animation::Clip>, 5> clips;
};

// Reimport, development and shipping must agree on the grip and clip layout.
inline PlayerMotion player_motion(const modules::Json& metadata, const modules::Json& binding,
                                  animation::Animator probe)
{
    const auto invalid = [] {
        throw modules::ValidationError("E_PLAYER_MOTION", "/settings/combat/animation",
            "The motion set needs its original rig, grip and attack, idle, walk, run, jump clips");
    };
    if (!binding.contains("motion_set") || !binding.contains("skin") || !binding.contains("attack_clip")) invalid();
    const auto& set = binding.at("motion_set");
    if (!set.is_object() || set.size() != 3 || !set.contains("hand_joint") || !set.contains("grip") ||
        !set.contains("skeleton_sha256")) invalid();
    const auto& hand = set.at("hand_joint");
    const auto& grip = set.at("grip");
    if (binding.at("skin") != 0 || binding.at("attack_clip") != 0 ||
        set.at("skeleton_sha256") != metadata.at("animation").at("skeleton_sha256") ||
        !hand.is_number_integer() || hand < 0 || hand >= metadata.at("skins").at(0).at("joints").size() ||
        !grip.is_array() || grip.size() != 3) invalid();
    for (const auto& v : grip) if (!v.is_number() || v < -4 || v > 4) invalid();
    PlayerMotion result{hand.get<std::size_t>()};
    constexpr std::array names{"attack", "idle", "walk", "run", "jump"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto clip = animation::Clip::from_cooked(metadata, i);
        if (!clip || clip->name() != names[i] || clip->duration_seconds() <= 0.) invalid();
        if (i == 0 && clip->duration_seconds() <= 8. / 60.) invalid();
        result.clips[i] = std::make_shared<animation::Clip>(std::move(*clip));
        if (!probe.on_event(0, result.clips[i], animation::Playback::once) || !probe.sample(0)) invalid();
    }
    return result;
}

}
