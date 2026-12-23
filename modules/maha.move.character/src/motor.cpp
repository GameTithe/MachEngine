#include "modules/maha.move.character/motor.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace maha::movement {
namespace {

using kernel::Diagnostic;
using kernel::Result;
using kernel::Vec3;
using contracts::movement::CharacterState;
using contracts::physics::BodyHandle;
using UuidKey = std::array<std::uint8_t, 16>;

std::unexpected<Diagnostic> fail(std::string code, std::string message, std::string path = {})
{
    return std::unexpected(Diagnostic{std::move(code), std::move(message), std::move(path)});
}

}

struct CharacterMotor::Active {
    struct Actor {
        BodyHandle proxy;
        CharacterState completed;
        kernel::OwnerToken control;
    };

    Result<Actor*> actor(kernel::Handle entity)
    {
        if (auto valid = scene.world()->world_transform(entity); !valid) return std::unexpected(valid.error());
        const auto found = std::ranges::find_if(actors, [entity](const auto& item) {
            return item.second.completed.entity == entity;
        });
        if (found == actors.end()) return fail("E_CHARACTER_OWNER", "Entity has no active CharacterMotor");
        return &found->second;
    }

    physics::Scene scene;
    std::map<UuidKey, Actor> actors;
    std::uint64_t completed_tick{};
};

CharacterMotor::CharacterMotor() = default;
CharacterMotor::~CharacterMotor() = default;

Result<void> CharacterMotor::open_candidate(const std::filesystem::path& path)
{
    const auto authored = world::AuthoringWorld::load(path);
    if (!authored) return std::unexpected(authored.error());
    return open_candidate(*authored);
}

Result<void> CharacterMotor::open_candidate(const world::AuthoringWorld& authored, std::uint64_t completed_tick)
{
    const auto characters = authored.character_motors();
    if (!characters) return std::unexpected(characters.error());
    auto candidate = std::make_unique<Active>();
    candidate->completed_tick = completed_tick;
    if (auto opened = candidate->scene.open_candidate(authored); !opened) return opened;
    for (const auto& setup : *characters) {
        const auto entity = candidate->scene.world()->resolve(setup.entity);
        if (!entity) return std::unexpected(entity.error());
        const auto transform = candidate->scene.world()->world_transform(*entity);
        if (!transform) return std::unexpected(transform.error());
        const auto handle = candidate->scene.queries()->attach_character(*entity, setup);
        if (!handle) return std::unexpected(handle.error());
        const auto& translation = transform->rows[3];
        candidate->actors.emplace(setup.entity.bytes,
            Active::Actor{*handle, {*entity, {translation[0], translation[1], translation[2]}, {},
                                    contracts::movement::GroundState::in_air, completed_tick}, {}});
    }
    active_.swap(candidate);
    return {};
}

Result<void> CharacterMotor::set_control_owner(kernel::Handle character, kernel::OwnerToken owner)
{
    if (!active_) return fail("E_CHARACTER_OWNER", "No active CharacterMotor scene");
    if (!owner) return fail("E_CHARACTER_OWNER", "Control input requires an active provider owner");
    const auto actor = active_->actor(character);
    if (!actor) return std::unexpected(actor.error());
    if ((*actor)->control && (*actor)->control != owner) {
        return fail("E_CHARACTER_OWNER", "A different control owner is already assigned to this Character");
    }
    (*actor)->control = owner;
    return {};
}

Result<void> CharacterMotor::step(std::uint64_t tick, std::span<const contracts::MoveIntent> intents)
{
    if (!active_) return fail("E_CHARACTER_OWNER", "No active CharacterMotor scene");
    if (tick == 0 || tick != active_->completed_tick + 1) {
        return fail("E_CHARACTER_TICK", "CharacterMotor requires the next fixed tick");
    }
    std::map<UuidKey, Vec3> velocities;
    for (const auto& intent : intents) {
        const auto& owner = intent.owner;
        const auto actor = active_->actors.find(owner.player.bytes);
        if (actor == active_->actors.end() || !owner.provider || actor->second.control != owner.provider) {
            return fail("E_CHARACTER_OWNER", "Move intent does not come from the assigned control owner", owner.player.str());
        }
        if (owner.tick != tick) return fail("E_CHARACTER_TICK", "Move intent is for a different fixed tick", owner.player.str());
        if (!velocities.emplace(owner.player.bytes, intent.velocity_mps).second) {
            return fail("E_CHARACTER_INTENT", "CharacterMotor accepts one movement intent per tick", owner.player.str());
        }
    }

    std::vector<physics::QueryWorld::CharacterDrive> drives;
    drives.reserve(active_->actors.size());
    for (const auto& [id, actor] : active_->actors) {
        const auto velocity = velocities.find(id);
        drives.push_back({actor.proxy, velocity == velocities.end() ? Vec3{} : velocity->second});
    }
    return active_->scene.queries()->drive_characters(drives, tick, [&](std::span<const CharacterState> completed) -> Result<void> {
        if (auto committed = active_->scene.world()->commit_character_feet(completed); !committed) return committed;
        auto state = completed.begin();
        for (auto& [id, actor] : active_->actors) actor.completed = *state++;
        active_->completed_tick = tick;
        return {};
    });
}

Result<CharacterState> CharacterMotor::state(kernel::Handle character) const
{
    if (!active_) return fail("E_CHARACTER_OWNER", "No active CharacterMotor scene");
    const auto actor = active_->actor(character);
    if (!actor) return std::unexpected(actor.error());
    return (*actor)->completed;
}

Result<Vec3> CharacterMotor::eye_position(kernel::Handle character, double eye_height_m) const
{
    const auto current = state(character);
    if (!current) return std::unexpected(current.error());
    auto eye = current->foot_position;
    eye.z += eye_height_m;
    if (eye_height_m < 0 || !std::isfinite(eye.z)) {
        return fail("E_CHARACTER_CONFIG", "Eye height requires a finite nonnegative world offset");
    }
    return eye;
}

Result<void> CharacterMotor::destroy(kernel::Handle character)
{
    if (!active_) return fail("E_CHARACTER_OWNER", "No active CharacterMotor scene");
    const auto actor = active_->actor(character);
    if (!actor) return std::unexpected(actor.error());
    auto* queries = active_->scene.queries();
    if (auto synced = queries->synchronize(); !synced) return synced;
    auto* play = active_->scene.world();
    if (auto destroyed = play->destroy_character(character); !destroyed) return destroyed;
    if (auto synced = queries->synchronize(); !synced) return synced;
    std::erase_if(active_->actors, [play](const auto& item) {
        return !play->world_transform(item.second.completed.entity);
    });
    return {};
}

world::PlayWorld* CharacterMotor::world() { return active_ ? active_->scene.world() : nullptr; }
const world::PlayWorld* CharacterMotor::world() const { return active_ ? active_->scene.world() : nullptr; }
const physics::QueryWorld* CharacterMotor::queries() const { return active_ ? active_->scene.queries() : nullptr; }

}
