#include "modules/maha.interaction.switch/switch.hpp"

#include "engine/contracts/arena_checkpoint.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.physics.jolt/adapter.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace maha::interaction {

kernel::Result<void> Switches::bind(const world::AuthoringWorld& authoring, const world::PlayWorld& play)
{
    const auto bodies = authoring.collider_bodies();
    if (!bodies) return std::unexpected(bodies.error());
    reset();
    std::map<std::string, std::size_t> by_id;
    for (const auto& body : *bodies) {
        const auto* box = std::get_if<contracts::physics::Box>(&body.collider.shape);
        if (body.collider.layer != contracts::physics::Layer::world_static || body.collider.is_trigger ||
            !box || box->half_extents.z < 0.45) continue;
        const auto handle = play.resolve(body.entity);
        if (!handle) continue;
        by_id.emplace(body.entity.str(), targets_.size());
        targets_.push_back({*handle, body.entity});
    }
    // Arena keeps an unscaled collider on the parent and a scaled render mesh on its child.
    const auto scene = authoring.to_json();
    for (const auto& entity : scene.at("entities")) {
        const auto& components = entity.at("components");
        if (!components.contains("mesh_renderer")) continue;
        const auto& owner = components.contains("collider") ? entity.at("id") : entity.at("parent");
        if (owner.is_null()) continue;
        const auto target = by_id.find(owner.get_ref<const std::string&>());
        if (target == by_id.end()) continue;
        const auto id = kernel::Uuid::parse(entity.at("id").get_ref<const std::string&>());
        if (!id) return std::unexpected(id.error());
        if (!play.resolve(*id)) continue;
        targets_[target->second].visible = true;
        surfaces_.emplace(id->bytes, target->second);
    }
    epoch_ = play.epoch();
    return {};
}

kernel::Result<void> Switches::press(const modules::ModuleHost& host, const world::AuthoringWorld& authoring,
    const world::PlayWorld& play, const physics::QueryWorld& queries, kernel::Handle actor, double yaw_rad)
{
    if (!host.invoke(host.owner_of(switch_module), switch_service) ||
        !host.invoke(host.owner_of("maha.input"), "input.actions") ||
        !host.invoke(host.owner_of("maha.physics.jolt"), "physics.query")) {
        return std::unexpected(kernel::Diagnostic{"E_INTERACTION_PROVIDER", "Switch requires active input and physics", switch_module});
    }
    if (queries.world_epoch() != play.epoch() || !std::isfinite(yaw_rad)) {
        return std::unexpected(kernel::Diagnostic{"E_INTERACTION_CONTEXT", "Invalid world or facing direction", switch_module});
    }
    const auto transform = play.world_transform(actor);
    if (!transform) return std::unexpected(transform.error());
    const auto& feet = transform->rows[3];
    // The first solid body controls the result, including a character blocking the switch.
    constexpr auto layers = contracts::physics::camera_layers |
        contracts::physics::layer_bit(contracts::physics::Layer::character);
    const auto hit = queries.raycast({feet[0], feet[1], feet[2] + 0.9}, {std::cos(yaw_rad), std::sin(yaw_rad), 0},
        switch_range_m, {layers, actor});
    if (!hit) return std::unexpected(hit.error());
    if (epoch_ != play.epoch()) {
        if (auto result = bind(authoring, play); !result) return result;
    }
    ++attempts_;
    last_.reset();
    distance_.reset();
    if (!*hit) {
        status_ = "miss";
        return {};
    }
    const auto& contact = **hit;
    distance_ = contact.distance;
    const auto target = std::ranges::find(targets_, contact.entity, &Target::handle);
    if (target == targets_.end() || !target->visible || std::abs(contact.normal.z) > 0.25 || contact.distance <= 0) {
        status_ = "blocked";
        return {};
    }
    if (!target->active && active_count_ >= arena::SwitchCheckpoint::capacity) {
        status_ = "limit";
        return {};
    }
    target->active = !target->active;
    if (target->active) ++active_count_;
    else --active_count_;
    last_ = target->id;
    status_ = target->active ? "on" : "off";
    return {};
}

kernel::Result<void> Switches::checkpoint(arena::SwitchCheckpoint& state) const
{
    arena::SwitchCheckpoint next;
    for (const auto& target : targets_) {
        if (!target.active) continue;
        if (next.count == next.entities.size()) {
            return std::unexpected(kernel::Diagnostic{"E_INTERACTION_STATE", "Too many active switches", switch_module});
        }
        next.entities[next.count++] = target.id;
    }
    std::ranges::sort(next.entities.begin(), next.entities.begin() + next.count, {}, &kernel::Uuid::bytes);
    if (next.count != active_count_ || !next.valid()) {
        return std::unexpected(kernel::Diagnostic{"E_INTERACTION_STATE", "Inconsistent active switches", switch_module});
    }
    state = next;
    return {};
}

kernel::Result<void> Switches::restore(const world::AuthoringWorld& authoring, const world::PlayWorld& play,
    const arena::SwitchCheckpoint& state)
{
    if (!state.valid()) {
        return std::unexpected(kernel::Diagnostic{"E_INTERACTION_STATE", "Invalid switch checkpoint", switch_module});
    }
    Switches next;
    if (state.count) {
        if (auto bound = next.bind(authoring, play); !bound) return bound;
        for (std::size_t i = 0; i < state.count; ++i) {
            const auto& id = state.entities[i];
            const auto target = std::ranges::find(next.targets_, id, &Target::id);
            if (target == next.targets_.end() || !target->visible) {
                return std::unexpected(kernel::Diagnostic{"E_INTERACTION_STATE", "Saved switch is unavailable", id.str()});
            }
            target->active = true;
        }
        next.active_count_ = state.count;
        next.status_ = "restored";
    }
    *this = std::move(next);
    return {};
}

void Switches::apply(contracts::RenderSnapshot& snapshot)
{
    tinted_draws_ = 0;
    if (!active_count_ || snapshot.world_epoch != epoch_) return;
    const auto tint = [&](const std::optional<kernel::Uuid>& id, std::array<float, 4>& color) {
        if (!id) return;
        const auto found = surfaces_.find(id->bytes);
        if (found == surfaces_.end() || !targets_[found->second].active) return;
        color = {0.06f, 1.f, 0.45f, color[3]};
        ++tinted_draws_;
    };
    for (auto& draw : snapshot.draws) tint(draw.entity, draw.color);
    for (auto& draw : snapshot.mesh_draws) tint(draw.entity, draw.tint);
}

nlohmann::json Switches::evidence() const
{
    using Json = nlohmann::json;
    auto active = Json::array();
    for (const auto& target : targets_) {
        if (target.active) active.push_back(target.id.str());
    }
    return {{"status", status_}, {"attempts", attempts_}, {"range_m", switch_range_m},
        {"entity", last_ ? Json(last_->str()) : Json(nullptr)}, {"active", status_ == "on"},
        {"distance_m", distance_ ? Json(*distance_) : Json(nullptr)}, {"active_entities", std::move(active)},
        {"tinted_draws", tinted_draws_}};
}

}
