#pragma once

#include "engine/kernel/kernel.hpp"

#include <optional>
#include <string>
#include <vector>

namespace maha::render {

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
};

struct RenderGraph {
    std::vector<GraphResource> resources;
    std::vector<GraphPass> passes;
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
