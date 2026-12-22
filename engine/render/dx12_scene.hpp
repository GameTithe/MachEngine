#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/render/render_graph.hpp"

#include <d3d12.h>
#include <cstddef>
#include <memory>
#include <string_view>

namespace maha::render {

struct Dx12Failure { kernel::Diagnostic info; };

class Dx12Scene {
public:
    struct Work;
    struct SkinBuffer {
        ID3D12Resource* resource;
        unsigned vertex_count;
    };

    explicit Dx12Scene(ID3D12Device* device);
    ~Dx12Scene();
    void resize(unsigned width, unsigned height);
    void install(const RenderGraph& graph, std::string_view shader, SceneStyleShaders style = {});
    std::shared_ptr<Work> prepare(const contracts::RenderSnapshot& snapshot, std::shared_ptr<Work> recycled);
    void record(const Work& work, ID3D12GraphicsCommandList* commands, ID3D12Resource* sdr,
                D3D12_CPU_DESCRIPTOR_HANDLE sdr_view, ID3D12Resource* swap_buffer,
                const contracts::RenderDebugOverlay* overlay);
    static SkinBuffer skin_buffer(const Work& work, std::size_t mesh_draw);
    std::uint64_t pipeline_generation() const noexcept;
    double shader_compile_ms() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
