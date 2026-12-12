#include "engine/render/render_graph.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace maha::render {
namespace {

std::unexpected<kernel::Diagnostic> invalid(std::string code, std::string message, std::string path)
{
    return std::unexpected(kernel::Diagnostic{std::move(code), std::move(message), std::move(path)});
}

bool valid_use(const GraphUse& use)
{
    using enum ResourceState;
    switch (use.state) {
    case copy_source:
    case shader_read:
    case vertex_buffer: return !use.write;
    case copy_destination:
    case render_target:
    case depth_write:
    case unordered_access: return use.write;
    default: return false;
    }
}

}

kernel::Result<CompiledGraph> compile_graph(const RenderGraph& graph)
{
    if (graph.passes.empty()) return invalid("E_RENDER_GRAPH", "Graph has no passes", "/passes");
    std::map<std::string, const GraphResource*> resources;
    std::map<std::string, ResourceState> states;
    for (const auto& resource : graph.resources) {
        if (resource.name.empty() || !resources.emplace(resource.name, &resource).second) {
            return invalid("E_RENDER_GRAPH_RESOURCE", "Resource names must be unique and nonempty", resource.name);
        }
        states.emplace(resource.name, resource.initial);
    }

    std::map<std::string, std::size_t> pass_ids;
    std::map<std::string, std::size_t> writers;
    for (std::size_t index = 0; index < graph.passes.size(); ++index) {
        const auto& pass = graph.passes[index];
        if (pass.name.empty() || !pass_ids.emplace(pass.name, index).second) {
            return invalid("E_RENDER_GRAPH_PASS", "Pass names must be unique and nonempty", pass.name);
        }
        std::set<std::string> used;
        for (const auto& use : pass.uses) {
            if (!resources.contains(use.resource) || !used.insert(use.resource).second || !valid_use(use)) {
                return invalid("E_RENDER_GRAPH_USE", "Resource use must be declared, unique and valid for its state", pass.name + "/" + use.resource);
            }
            if (use.write && !writers.emplace(use.resource, index).second) {
                return invalid("E_RENDER_GRAPH_WRITER", "A resource version must have one writer", use.resource);
            }
        }
    }

    std::vector<std::set<std::size_t>> dependencies(graph.passes.size());
    for (std::size_t index = 0; index < graph.passes.size(); ++index) {
        const auto& pass = graph.passes[index];
        for (const auto& name : pass.after) {
            const auto predecessor = pass_ids.find(name);
            if (predecessor == pass_ids.end()) {
                return invalid("E_RENDER_GRAPH_PASS", "Pass dependency does not exist", pass.name + "/" + name);
            }
            dependencies[index].insert(predecessor->second);
        }
        for (const auto& use : pass.uses) {
            if (use.write) continue;
            const auto writer = writers.find(use.resource);
            if (writer != writers.end()) {
                dependencies[index].insert(writer->second);
            } else if (!resources.at(use.resource)->imported) {
                return invalid("E_RENDER_GRAPH_INPUT", "Read requires an imported resource or a producer", pass.name + "/" + use.resource);
            }
        }
    }

    CompiledGraph compiled;
    std::vector<bool> executed(graph.passes.size());
    for (std::size_t step = 0; step < graph.passes.size(); ++step) {
        std::optional<std::size_t> next;
        for (std::size_t index = 0; index < graph.passes.size(); ++index) {
            if (!executed[index] && std::ranges::all_of(dependencies[index], [&](std::size_t dependency) { return executed[dependency]; })) {
                next = index;
                break;
            }
        }
        if (!next) return invalid("E_RENDER_GRAPH_CYCLE", "Pass dependencies contain a cycle", "/passes");
        executed[*next] = true;
        const auto& pass = graph.passes[*next];
        CompiledPass compiled_pass{pass.name};
        for (const auto& use : pass.uses) {
            auto& state = states.at(use.resource);
            if (state == use.state) continue;
            compiled_pass.transitions.push_back({use.resource, state, use.state});
            state = use.state;
        }
        compiled.passes.push_back(std::move(compiled_pass));
    }
    for (const auto& resource : graph.resources) {
        const auto state = states.at(resource.name);
        if (resource.final && *resource.final != state) {
            compiled.final_transitions.push_back({resource.name, state, *resource.final});
        }
    }
    return compiled;
}

RenderGraph scene_render_graph()
{
    using enum ResourceState;
    return RenderGraph{
        {
            {"skinned", unordered_access},
            {"shadow", depth_write, depth_write},
            {"depth", depth_write, depth_write},
            {"normal", render_target, render_target},
            {"mask", render_target, render_target},
            {"hdr", render_target, render_target},
            {"sdr", render_target, render_target},
            {"swap", present, present, true},
        },
        {
            {"upload"},
            {"skin", {{"skinned", unordered_access, true}}, {"upload"}},
            {"shadow", {{"skinned", vertex_buffer}, {"shadow", depth_write, true}}},
            {"geometry", {{"skinned", vertex_buffer}, {"shadow", shader_read},
                {"depth", depth_write, true}, {"normal", render_target, true}, {"hdr", render_target, true},
                {"mask", render_target, true}}},
            {"resolve", {{"hdr", shader_read}, {"normal", shader_read}, {"depth", shader_read}, {"mask", shader_read},
                {"sdr", render_target, true}}},
            {"present", {{"sdr", copy_source}, {"swap", copy_destination, true}}},
        },
    };
}

}
