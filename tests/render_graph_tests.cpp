#include "engine/render/render_graph.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {

void check(bool value, std::string_view cause)
{
    if (!value) throw std::runtime_error(std::string(cause));
}

void rejected(const maha::render::RenderGraph& graph, std::string_view code)
{
    const auto compiled = maha::render::compile_graph(graph);
    check(!compiled && compiled.error().code == code, code);
}

}

int main()
try {
    using namespace maha::render;
    using enum ResourceState;
    auto graph = scene_render_graph();
    std::ranges::reverse(graph.passes);
    const auto compiled = compile_graph(graph);
    check(compiled.has_value(), "Expected a compiled scene graph");
    const std::array<std::string_view, 6> order{"upload", "skin", "shadow", "geometry", "resolve", "present"};
    check(std::ranges::equal(compiled->passes, order, {}, &CompiledPass::name), "Unexpected scene graph order");
    const auto& transitions = compiled->passes[3].transitions;
    check(std::ranges::any_of(transitions, [](const auto& step) {
        return step.resource == "shadow" && step.before == depth_write && step.after == shader_read;
    }), "Geometry must transition the shadow resource from DSV to SRV");
    check(std::ranges::any_of(compiled->final_transitions, [](const auto& step) {
        return step.resource == "swap" && step.before == copy_destination && step.after == present;
    }), "Graph must restore the back buffer's present state");
    auto bad = graph;
    bad.passes.back().after.push_back("present");
    rejected(bad, "E_RENDER_GRAPH_CYCLE");
    bad = graph;
    bad.passes.back().uses.push_back({"hdr", render_target, true});
    rejected(bad, "E_RENDER_GRAPH_WRITER");
    bad = graph;
    bad.passes.back().uses.push_back({"missing", shader_read});
    rejected(bad, "E_RENDER_GRAPH_USE");
    bad = graph;
    bad.resources.push_back({"uninitialized"});
    bad.passes.back().uses.push_back({"uninitialized", shader_read});
    rejected(bad, "E_RENDER_GRAPH_INPUT");
    std::cout << "Render graph order, transitions and invalid candidate checks passed\n";
    return 0;
} catch (const std::exception& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
}
