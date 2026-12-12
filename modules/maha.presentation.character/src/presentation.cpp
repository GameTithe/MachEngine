#include "modules/maha.presentation.character/presentation.hpp"

#include "engine/modules/module_host.hpp"

#include <algorithm>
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
    if (!settings.is_object() || settings.size() != 1 || !settings.contains("head_sections")
        || !settings["head_sections"].is_array() || settings["head_sections"].size() > 256) {
        return invalid("Expected a bounded head_sections array");
    }
    CharacterPresentation result;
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
