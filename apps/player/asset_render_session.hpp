#pragma once

#include "engine/assets/render_asset.hpp"
#include "engine/modules/module_host.hpp"

#include <map>

namespace maha::camera { struct ViewDescription; }
namespace maha::presentation { class CharacterPresentation; struct OwnerHeadView; }
namespace maha::world { class AuthoringWorld; }

namespace maha::runtime {

struct CharacterPresentationFrame {
    const presentation::CharacterPresentation& presentation;
    const camera::ViewDescription* view{};
    const presentation::OwnerHeadView* owner{};
    double yaw{};
};

class AssetRenderSession {
public:
    AssetRenderSession(std::filesystem::path project, const modules::ModuleHost& host);

    bool ensure_loaded(kernel::Uuid id);
    void append_mesh_draws(contracts::RenderSnapshot& snapshot, const contracts::ActorRenderPose* actor_pose = nullptr,
        const CharacterPresentationFrame* character = nullptr) const;
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
    void validate_head_sections(const presentation::CharacterPresentation& presentation, const world::AuthoringWorld& scene) const;
#endif

private:
    struct BindPose {
        std::string skeleton_sha256;
        std::vector<kernel::Mat4> palette;
    };

    struct Entry {
        assets::CookedRenderAsset asset;
        std::map<std::size_t, BindPose> bind_palettes;
    };

    std::filesystem::path project_;
    const modules::ModuleHost& host_;
    std::map<std::string, Entry, std::less<>> entries_;
};

}
