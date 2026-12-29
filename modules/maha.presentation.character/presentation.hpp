#pragma once

#include "engine/camera/view.hpp"
#include "engine/contracts/render_snapshot.hpp"

#include <nlohmann/json_fwd.hpp>

namespace maha::modules { class ModuleHost; }

namespace maha::presentation {

inline constexpr auto module_id = "maha.presentation.character";
inline constexpr auto service = "presentation.character";

struct HeadSection {
    kernel::Uuid actor;
    kernel::Uuid mesh_entity;
    std::uint32_t node{};
};

struct Loadout {
    kernel::Uuid actor;
    std::optional<kernel::Uuid> weapon;
};

struct OwnerHeadView {
    kernel::Uuid actor;
    kernel::Handle target;
    std::uint64_t view_id{};
    bool hide_head_for_owner{};
    bool show_head_in_world{true};
    bool cast_head_shadow{true};
};

struct DrawVisibility {
    bool visible{true};
    bool casts_shadow{true};
};

class CharacterPresentation {
public:
    static kernel::Result<CharacterPresentation> create(const modules::ModuleHost&, const nlohmann::json& settings);

    std::span<const HeadSection> head_sections() const { return head_sections_; }
    const std::optional<Loadout>& loadout() const { return loadout_; }
    void face_aim(std::span<contracts::DrawInstance> draws, double yaw,
                  const kernel::Mat4* arm_pose = nullptr) const;
    DrawVisibility visibility(const kernel::Uuid& mesh_entity, std::size_t node, std::uint64_t world_epoch,
        const camera::ViewDescription* view, const OwnerHeadView* owner) const;

private:
    std::vector<HeadSection> head_sections_;
    std::optional<Loadout> loadout_;
};

}
