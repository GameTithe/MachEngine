#pragma once

struct ID3D12CommandQueue;
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

namespace maha::render {

// The caller owns the compositor. The render thread grants access only while recording a frame.
struct Dx12Compositor {
    virtual ~Dx12Compositor() = default;
    virtual void initialize(ID3D12Device*, ID3D12CommandQueue*, unsigned frame_count) = 0;
    // Restore the scene to RENDER_TARGET and the back buffer to PRESENT before returning.
    virtual void record(ID3D12GraphicsCommandList*, ID3D12Resource* scene,
                        ID3D12Resource* back_buffer, unsigned frame_index) = 0;
};

}
