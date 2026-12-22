#pragma once

#include "engine/kernel/kernel.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace maha::render {

struct SceneStyleShaders {
    std::string_view material;
    std::string_view resolve;
    bool requires_ibl{};
    bool requires_toon{};
};

inline constexpr std::string_view scene_style_layout_signature =
    "maha.scene-style.v1:draw-464:t0-5=material-shadow:t6-7=hdr-cube:t8=brdf:s0-5:resolve-hdr-normal-depth-mask";

enum class ResourceState { common, copy_source, copy_destination, render_target, depth_write,
                           shader_read, unordered_access, vertex_buffer, present };

struct GraphResource {
    std::string name;
    ResourceState initial{ResourceState::common};
    std::optional<ResourceState> final;
    bool imported{};
    bool operator==(const GraphResource&) const = default;
};

struct GraphUse {
    std::string resource;
    ResourceState state;
    bool write{};
    bool operator==(const GraphUse&) const = default;
};

struct GraphPass {
    std::string name;
    std::vector<GraphUse> uses;
    std::vector<std::string> after;
    bool operator==(const GraphPass&) const = default;
};

struct RenderGraph {
    std::vector<GraphResource> resources;
    std::vector<GraphPass> passes;
    bool operator==(const RenderGraph&) const = default;
};

struct GraphTransition {
    std::string resource;
    ResourceState before;
    ResourceState after;
};

struct CompiledPass {
    std::string name;
    std::vector<GraphTransition> transitions;
};

struct CompiledGraph {
    std::vector<CompiledPass> passes;
    std::vector<GraphTransition> final_transitions;
};

kernel::Result<CompiledGraph> compile_graph(const RenderGraph& graph);
RenderGraph scene_render_graph();

}
