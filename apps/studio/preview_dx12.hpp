#pragma once

#include "preview_assets.hpp"
#include "model_preview.hpp"

namespace maha::studio::preview {

struct Camera {
    Float3 eye{}, right{}, up{};
    Float2 scale{}, pan{};
    float exposure{}, light{};
    unsigned mode{};
    bool toon{};
    Float4 clear{};
};

struct Surface {
    ImTextureID id{};
    std::shared_ptr<void> resource;
};

// The engine waits on this swap-chain slot's fence before invoking record.
// Both ImGui references and preview commands get pinned to that same slot.
class Renderer {
public:
    Renderer(ID3D12Device*, ID3D12DescriptorHeap*, unsigned first, unsigned count, unsigned frames);
    ~Renderer();
    void begin(ID3D12GraphicsCommandList*, unsigned frame);
    ImTextureID sample(const Surface& surface);
    Surface upload(const contracts::RenderTexture& texture);
    bool prepare();
    void load(const Model& model);
    Surface render(const Camera& camera, const Info& info, unsigned width, unsigned height);
    bool low_memory(bool already_reduced) const;
    void clear();

private:
    struct Data;
    std::unique_ptr<Data> data_;
};

}
