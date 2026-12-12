#pragma once

#include "engine/camera/view.hpp"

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
    DrawVisibility visibility(const kernel::Uuid& mesh_entity, std::size_t node, std::uint64_t world_epoch,
        const camera::ViewDescription* view, const OwnerHeadView* owner) const;

private:
    std::vector<HeadSection> head_sections_;
};

}
