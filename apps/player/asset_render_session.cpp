#include "apps/player/asset_render_session.hpp"
#include "engine/contracts/primitive_mesh.hpp"

#ifdef MAHA_PLAYER_HAS_ANIMATION
#include "engine/contracts/animation_pose.hpp"
#endif

#include <algorithm>

namespace maha::runtime {

AssetRenderSession::AssetRenderSession(std::filesystem::path project, const modules::ModuleHost& host)
    : project_(std::move(project)), host_(host)
{
}

bool AssetRenderSession::ensure_loaded(kernel::Uuid id)
{
    const auto key = id.str();
    if (entries_.contains(key)) return true;
    const auto ready = assets::read_ready_asset(project_, id);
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

void AssetRenderSession::append_mesh_draws(contracts::RenderSnapshot& snapshot, const contracts::ActorRenderPose* actor_pose) const
{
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
            snapshot.mesh_draws.push_back({entry->second.asset.geometry, part.primitive, transform,
                std::move(pose), draw.color, draw.entity});
        }
        return true;
    });
}

}
