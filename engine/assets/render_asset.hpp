#pragma once

#include "engine/assets/ready.hpp"
#include "engine/contracts/render_snapshot.hpp"

namespace maha::assets {

struct RenderPart {
    std::uint32_t primitive{};
    std::size_t node{};
    kernel::Mat4 bind_world = kernel::Mat4::identity();
    std::optional<std::size_t> skin;
};

struct CookedRenderAsset {
    std::shared_ptr<const contracts::RenderAsset> geometry;
    std::vector<RenderPart> parts;
};

CookedRenderAsset load_render_asset(const ReadyAsset& ready);

}
