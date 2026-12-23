#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/render/render_graph.hpp"

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace maha::render {

struct Dx12Compositor;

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
    std::uint64_t visible_mesh_draws{};
    std::uint64_t shadow_mesh_draws{};
    bool software_adapter{};
};

struct SkinReadback {
    std::uint64_t tick{};
    std::size_t mesh_draw{};
    std::uint64_t scene_fence{};
    std::uint64_t copy_fence{};
    std::vector<std::array<float, 3>> positions_m;
};

struct Dx12GpuFrame {
    std::uint64_t submitted_frame{};
    double gpu_ms{};
};

struct Dx12Measurement {
    std::vector<Dx12GpuFrame> frames;
    std::uint64_t local_memory_peak_bytes{};
    bool local_memory_available{};
    double shader_compile_ms{};
    std::string adapter;
    std::optional<std::string> driver;
};

class Dx12Renderer {
public:
    static kernel::Result<Dx12Renderer> create(void* hwnd, unsigned width, unsigned height,
                                              bool debug_layer = false, std::string_view shader = {},
                                              bool software_dx12 = false);
    Dx12Renderer(Dx12Renderer&&) noexcept;
    Dx12Renderer& operator=(Dx12Renderer&&) noexcept;
    ~Dx12Renderer();

    kernel::Result<void> resize(unsigned width, unsigned height);
    kernel::Result<void> initialize_compositor(Dx12Compositor& compositor);
    kernel::Result<void> draw(const contracts::RenderSnapshot& snapshot, bool vsync = true,
                              Dx12Compositor* compositor = nullptr);
    kernel::Result<void> install_scene_pipeline(const RenderGraph& graph, std::string_view shader = {});
    kernel::Result<void> install_style_pipeline(const RenderGraph& graph, SceneStyleShaders shaders);
    kernel::Result<SkinReadback> readback_skin(std::uint64_t expected_tick, std::size_t mesh_draw);
    kernel::Result<void> capture_bmp(const std::filesystem::path& destination);
    kernel::Result<void> wait_idle();
    kernel::Result<void> begin_measurement();
    kernel::Result<Dx12Measurement> end_measurement();
    Dx12Stats stats() const;
    std::vector<kernel::Diagnostic> validation_errors() const;

private:
    friend struct Dx12Preview;
    struct State;
    explicit Dx12Renderer(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

#ifdef MAHA_DEVELOPMENT_OVERLAY
struct Dx12Preview {
    unsigned width{}, height{}, bytes{};
    static kernel::Result<Dx12Preview> capture_bmp(Dx12Renderer& renderer, std::span<std::byte> output,
                                                   unsigned max_width, unsigned max_height);
};
#endif

}
