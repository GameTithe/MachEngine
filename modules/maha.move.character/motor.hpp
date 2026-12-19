#pragma once

#include "engine/contracts/game_intent.hpp"
#include "modules/maha.physics.jolt/adapter.hpp"

namespace maha::movement {

class CharacterMotor {
public:
    CharacterMotor();
    ~CharacterMotor();
    CharacterMotor(const CharacterMotor&) = delete;
    CharacterMotor& operator=(const CharacterMotor&) = delete;

    kernel::Result<void> open_candidate(const std::filesystem::path& path);
    kernel::Result<void> open_candidate(const world::AuthoringWorld& authored, std::uint64_t completed_tick = 0);
    kernel::Result<void> set_control_owner(kernel::Handle character, kernel::OwnerToken owner);
    kernel::Result<void> step(std::uint64_t tick, std::span<const contracts::MoveIntent> intents = {});
    kernel::Result<contracts::movement::CharacterState> state(kernel::Handle character) const;
    kernel::Result<kernel::Vec3> eye_position(kernel::Handle character, double eye_height_m) const;
    kernel::Result<void> destroy(kernel::Handle character);
    world::PlayWorld* world();
    const world::PlayWorld* world() const;
    const physics::QueryWorld* queries() const;

private:
    struct Active;
    std::unique_ptr<Active> active_;
};

}
