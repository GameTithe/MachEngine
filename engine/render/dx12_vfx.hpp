#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include <d3d12.h>

namespace maha::render {

class Dx12Vfx {
public:
    struct Work;

    // Each slot owns its uploads until the parent frame's fence has completed.
    void prepare(ID3D12Device* device, DXGI_FORMAT target, ID3D12Resource* depth,
                 const contracts::RenderSnapshot& snapshot, std::shared_ptr<Work>& slot, double& compile_ms);
    void record(const Work& work, ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE target) const;

private:
    struct Pipeline;
    std::shared_ptr<Pipeline> pipeline_;
};

}
