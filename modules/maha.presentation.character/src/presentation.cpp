#include "modules/maha.presentation.character/presentation.hpp"

#include "engine/modules/module_host.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

#include <nlohmann/json.hpp>

namespace maha::presentation {
namespace {

std::unexpected<kernel::Diagnostic> invalid(std::string message)
{
    return std::unexpected(kernel::Diagnostic{"E_CHARACTER_PRESENTATION", std::move(message), "/settings/character_presentation"});
}

}

kernel::Result<CharacterPresentation> CharacterPresentation::create(
    const modules::ModuleHost& host, const nlohmann::json& settings)
{
    if (!host.invoke(host.owner_of(module_id), service)
        || !host.invoke(host.owner_of("maha.animation"), "animation.pose")) {
        return invalid("Character presentation requires active presentation and animation providers");
    }
    if (!settings.is_object() || settings.size() != (settings.contains("loadout") ? 2u : 1u) || !settings.contains("head_sections")
        || !settings["head_sections"].is_array() || settings["head_sections"].size() > 256) {
        return invalid("Expected a bounded head_sections array");
    }
    CharacterPresentation result;
    if (settings.contains("loadout")) {
        const auto& slots = settings.at("loadout");
        if (!slots.is_object() || slots.size() != 2 || !slots.contains("actor") || !slots.at("actor").is_string()
            || !slots.contains("weapon") || !(slots.at("weapon").is_null() || slots.at("weapon").is_string()))
            return invalid("Expected a player UUID and optional weapon entity UUID");
        const auto actor = kernel::Uuid::parse(slots.at("actor").get<std::string>());
        if (!actor) return invalid("Invalid loadout actor");
        result.loadout_ = Loadout{*actor, std::nullopt};
        if (!slots.at("weapon").is_null()) {
            const auto weapon = kernel::Uuid::parse(slots.at("weapon").get<std::string>());
            if (!weapon || *weapon == *actor) return invalid("Invalid held weapon entity");
            result.loadout_->weapon = *weapon;
        }
    }
    std::set<std::pair<std::array<std::uint8_t, 16>, std::uint32_t>> keys;
    for (const auto& section : settings["head_sections"]) {
        if (!section.is_object() || section.size() != 3 || !section.contains("actor")
            || !section["actor"].is_string() || !section.contains("mesh_entity") || !section["mesh_entity"].is_string()
            || !section.contains("node") || !section["node"].is_number_integer()
            || section["node"].get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max()) {
            return invalid("Head sections require actor and mesh entity UUIDs and a nonnegative glTF node index");
        }
        const auto actor = kernel::Uuid::parse(section["actor"].get_ref<const std::string&>());
        const auto mesh = kernel::Uuid::parse(section["mesh_entity"].get_ref<const std::string&>());
        const auto node = section["node"].get<std::uint32_t>();
        if (!actor || !mesh || !keys.emplace(mesh->bytes, node).second) {
            return invalid("Invalid head section UUID or duplicate mesh node");
        }
        result.head_sections_.push_back({*actor, *mesh, node});
    }
    return result;
}

void CharacterPresentation::face_aim(std::span<contracts::DrawInstance> draws, double yaw,
                                     const kernel::Mat4* arm_pose) const
{
    if (!loadout_ || !std::isfinite(yaw)) return;
    const auto actor = std::ranges::find_if(draws, [&](const auto& draw) { return draw.entity == loadout_->actor; });
    if (actor == draws.end()) return;
    // The motor owns translation. Rotate both interpolated visuals around the same foot pivot.
    const auto& forward = actor->world.rows[0];
    const auto turn = yaw - std::atan2(forward[1], forward[0]);
    const auto c = std::cos(turn), s = std::sin(turn);
    const auto& pivot = actor->world.rows[3];
    auto delta = kernel::Mat4::identity();
    delta.rows[0] = {c, s, 0, 0};
    delta.rows[1] = {-s, c, 0, 0};
    delta.rows[3] = {pivot[0] * (1-c) + pivot[1] * s, pivot[1] * (1-c) - pivot[0] * s, 0, 1};
    const auto facing = actor->world * delta;
    if (loadout_->weapon) {
        const auto held = std::ranges::find_if(draws, [&](const auto& draw) { return draw.entity == loadout_->weapon; });
        if (held != draws.end()) {
            held->world = held->world * delta;
            // Skin palettes apply the bind-to-animated delta in the owner's local space.
            if (arm_pose) {
                if (const auto local = kernel::inverse(facing))
                    held->world = held->world * *local * *arm_pose * facing;
            }
        }
    }
    actor->world = facing;
}

DrawVisibility CharacterPresentation::visibility(const kernel::Uuid& mesh_entity, std::size_t node,
    std::uint64_t world_epoch, const camera::ViewDescription* view, const OwnerHeadView* owner) const
{
    if (!owner || !view || owner->target.epoch != world_epoch) return {};
    const auto section = std::ranges::find_if(head_sections_, [&](const HeadSection& head) {
        return head.actor == owner->actor && head.mesh_entity == mesh_entity && head.node == node;
    });
    if (section == head_sections_.end()) return {};
    const bool owner_view = owner->view_id != 0 && view->view_id == owner->view_id && view->target == owner->target;
    return {owner_view ? !owner->hide_head_for_owner : owner->show_head_in_world, owner->cast_head_shadow};
}

}
