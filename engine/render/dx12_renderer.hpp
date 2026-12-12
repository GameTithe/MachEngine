#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/render/render_graph.hpp"

#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace maha::render {

struct Dx12Stats {
    std::string adapter;
    std::uint64_t submitted_frames{};
    std::uint64_t signaled_fences{};
    std::uint64_t allocator_reuses{};
    std::uint64_t resize_count{};
    std::uint64_t completed_fence{};
    bool debug_layer{};
    bool suspended{};
    std::uint64_t scene_frames{};
    std::uint64_t skinned_draws{};
    std::uint64_t pipeline_generation{};
};

class Dx12Renderer {
public:
    static kernel::Result<Dx12Renderer> create(void* hwnd, unsigned width, unsigned height,
                                              bool debug_layer = false, std::string_view shader = {});
    Dx12Renderer(Dx12Renderer&&) noexcept;
    Dx12Renderer& operator=(Dx12Renderer&&) noexcept;
    ~Dx12Renderer();

    kernel::Result<void> resize(unsigned width, unsigned height);
    kernel::Result<void> draw(const contracts::RenderSnapshot& snapshot, bool vsync = true);
    kernel::Result<void> install_scene_pipeline(const RenderGraph& graph, std::string_view shader = {});
    kernel::Result<void> capture_bmp(const std::filesystem::path& destination);
    kernel::Result<void> wait_idle();
    Dx12Stats stats() const;
    std::vector<kernel::Diagnostic> validation_errors() const;

private:
    struct State;
    explicit Dx12Renderer(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

}
