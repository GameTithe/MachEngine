#include "apps/player/asset_render_session.hpp"
#include "engine/assets/verified_reference.hpp"
#include "engine/contracts/primitive_mesh.hpp"
#include "engine/contracts/avatar_grip.hpp"

#ifdef MAHA_PLAYER_HAS_ANIMATION
#include "engine/contracts/animation_pose.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
#include "engine/world/world.hpp"
#include "modules/maha.presentation.character/presentation.hpp"
#endif

#include <algorithm>

namespace maha::runtime {

AssetRenderSession::AssetRenderSession(std::filesystem::path project, const modules::ModuleHost& host)
    : project_(std::move(project)), host_(host)
{
}

bool AssetRenderSession::ensure_loaded(kernel::Uuid id, const Cache* previous)
{
    const auto key = id.str();
    if (entries_.contains(key)) return true;
    if (previous) {
        const auto old = previous->entries.find(key);
        if (old != previous->entries.end() &&
            assets::VerifiedReference::matches(project_, id, old->second.asset.geometry->content_id)) {
            entries_.emplace(key, old->second);
            return true;
        }
    }
    const auto ready = previous ? assets::VerifiedReference::load(project_, id) : assets::read_ready_asset(project_, id);
    if (!ready) return false;

    Entry entry;
    entry.asset = assets::load_render_asset(*ready);
    for (const auto& part : entry.asset.parts) {
        if (!part.skin || entry.bind_palettes.contains(*part.skin)) continue;
#ifdef MAHA_PLAYER_HAS_ANIMATION
        if (host_.invoke(host_.owner_of("maha.animation"), "animation.pose")) {
            auto rig = animation::Rig::from_cooked(ready->metadata, *part.skin);
            if (!rig) throw modules::ValidationError(rig.error().code, rig.error().path, rig.error().message);
            auto signature = rig->skeleton_sha256();
            const animation::Animator animator(std::move(*rig));
            auto pose = animator.sample(0);
            if (!pose) throw modules::ValidationError(pose.error().code, pose.error().path, pose.error().message);
            entry.bind_palettes.emplace(*part.skin, BindPose{std::move(signature), std::move(pose->joint_palette)});
            continue;
        }
#endif
        throw modules::ValidationError("E_ASSET_POSE", key, "A skinned mesh requires the selected animation provider");
    }
    entries_.emplace(key, std::move(entry));
    return true;
}

#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
void AssetRenderSession::validate_head_sections(
    const presentation::CharacterPresentation& presentation, const world::AuthoringWorld& scene) const
{
    const auto authored = scene.to_json();
    const auto& entities = authored.at("entities");
    const auto find_entity = [&](std::string_view id) {
        return std::ranges::find_if(entities, [&](const modules::Json& entity) {
            return entity.at("id").get_ref<const std::string&>() == id;
        });
    };
    if (const auto& slots = presentation.loadout()) {
        const auto actor = find_entity(slots->actor.str());
        constexpr auto path = "/settings/character_presentation/loadout";
        if (actor == entities.end() || !actor->at("components").contains("character_motor") ||
            !actor->at("components").contains("mesh_renderer"))
            throw modules::ValidationError("E_CHARACTER_PRESENTATION", path, "Loadout needs a visible character");
        if (slots->weapon) {
            const auto held = find_entity(slots->weapon->str());
            if (held == entities.end() || held->at("parent") != actor->at("id") ||
                !held->at("components").contains("mesh_renderer"))
                throw modules::ValidationError("E_CHARACTER_PRESENTATION", path, "Weapon must be a child mesh of its owner");
        }
    }
    for (const auto& section : presentation.head_sections()) {
        const auto actor = find_entity(section.actor.str());
        const auto mesh = find_entity(section.mesh_entity.str());
        constexpr auto location = "/settings/character_presentation/head_sections";
        if (actor == entities.end() || !actor->at("components").contains("character_motor")
            || mesh == entities.end() || !mesh->at("components").contains("mesh_renderer")) {
            throw modules::ValidationError("E_CHARACTER_PRESENTATION", location, "Head sections require a motor and a mesh entity");
        }
        const auto asset_key = mesh->at("components").at("mesh_renderer").at("asset_id").get_ref<const std::string&>();
        const auto entry = entries_.find(asset_key);
        if (entry == entries_.end() || std::ranges::find(entry->second.asset.parts, section.node, &assets::RenderPart::node)
            == entry->second.asset.parts.end()) {
            throw modules::ValidationError("E_CHARACTER_PRESENTATION", location, "Head section does not refer to a cooked mesh node");
        }
        auto ancestor = mesh;
        while (ancestor != actor && ancestor != entities.end()
            && !ancestor->at("components").contains("character_motor") && !ancestor->at("parent").is_null()) {
            ancestor = find_entity(ancestor->at("parent").get_ref<const std::string&>());
        }
        if (ancestor != actor) {
            throw modules::ValidationError("E_CHARACTER_PRESENTATION", location, "Head mesh must belong to the selected actor");
        }
    }
}
#endif

void AssetRenderSession::append_mesh_draws(contracts::RenderSnapshot& snapshot, const contracts::ActorRenderPose* actor_pose,
    [[maybe_unused]] const CharacterPresentationFrame* character) const
{
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
    if (character && character->presentation.loadout()) {
        const auto& slots = *character->presentation.loadout();
        const kernel::Mat4* arm_pose = nullptr;
        if (slots.weapon && actor_pose && actor_pose->entity == slots.actor && actor_pose->skin == 0 &&
            actor_pose->pose && actor_pose->pose->tick == snapshot.tick) {
            const auto& palette = actor_pose->pose->joint_palette;
            for (const auto& draw : snapshot.draws) {
                if (draw.entity != slots.actor) continue;
                const auto owner = entries_.find(draw.mesh);
                if (owner == entries_.end() || !owner->second.bind_palettes.contains(0)) continue;
                const auto& bind = owner->second.bind_palettes.at(0);
                if (bind.skeleton_sha256.empty() || bind.skeleton_sha256 != actor_pose->skeleton_sha256 ||
                    palette.size() != bind.palette.size()) continue;
                if (actor_pose->hand_joint && *actor_pose->hand_joint < palette.size())
                    arm_pose = &palette[*actor_pose->hand_joint];
                else if (draw.mesh == contracts::arena_avatar && palette.size() == 2)
                    arm_pose = &palette[1];
            }
        }
        character->presentation.face_aim(snapshot.draws, character->yaw, arm_pose);
    }
#endif
    std::erase_if(snapshot.draws, [&](const contracts::DrawInstance& draw) {
        if (contracts::primitive_mesh(draw.mesh)) return false;
        const auto entry = entries_.find(draw.mesh);
        if (entry == entries_.end()) throw modules::ValidationError("E_ASSET_RENDER", draw.mesh, "Scene draw references an unloaded asset");
        std::map<std::size_t, std::shared_ptr<const contracts::RenderPose>> poses;
        for (const auto& part : entry->second.asset.parts) {
            std::shared_ptr<const contracts::RenderPose> pose;
            auto transform = draw.world;
            if (part.skin) {
                auto [it, inserted] = poses.try_emplace(*part.skin);
                if (inserted) {
                    const auto& bind = entry->second.bind_palettes.at(*part.skin);
                    const bool matches = actor_pose && draw.entity == actor_pose->entity && *part.skin == actor_pose->skin
                        && !bind.skeleton_sha256.empty() && bind.skeleton_sha256 == actor_pose->skeleton_sha256
                        && actor_pose->pose && actor_pose->pose->tick == snapshot.tick
                        && actor_pose->pose->joint_palette.size() == bind.palette.size();
                    it->second = matches ? actor_pose->pose : std::make_shared<const contracts::RenderPose>(
                        contracts::RenderPose{snapshot.tick, bind.palette});
                }
                pose = it->second;
            } else {
                transform = part.bind_world * transform;
            }
            contracts::RenderMeshDraw packet{entry->second.asset.geometry, part.primitive, transform,
                std::move(pose), draw.color, draw.entity};
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
            if (character && draw.entity) {
                const auto flag = character->presentation.visibility(*draw.entity, part.node, snapshot.world_epoch,
                    character->view, character->owner);
                packet.visible = flag.visible;
                packet.casts_shadow = flag.casts_shadow;
                packet.world_outline = flag.visible;
            }
#endif
            packet.cooked_node = part.node;
            snapshot.mesh_draws.push_back(std::move(packet));
        }
        return true;
    });
}

}
