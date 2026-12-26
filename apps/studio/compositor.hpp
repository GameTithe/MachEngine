#pragma once

#include "model_preview.hpp"
#include "engine/render/dx12_compositor.hpp"
#include <imgui.h>
#include "engine/render/dx12_renderer.hpp"
#include <span>
#include <memory>
#include <string>
#include <vector>

namespace maha::studio {

class Compositor final : public render::Dx12Compositor {
public:
    Compositor();
    ~Compositor() override;
    void initialize(ID3D12Device*, ID3D12CommandQueue*, unsigned) override;
    void record(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*, unsigned) override;
    void resized();
    ImTextureID texture() const;
    ModelPreview& preview() { return preview_; }
    const ModelPreview& preview() const { return preview_; }
    bool capture_ui{};
private:
    struct Data;
    std::unique_ptr<Data> data_;
    ModelPreview preview_;
};

struct Region {
    int x{}, y{}, width{}, height{};
};

void read_editor_bmp(render::Dx12Renderer& renderer, unsigned width, unsigned height, std::vector<std::byte>& image);
std::string encode_png(std::span<std::byte> image, unsigned width, unsigned height,
                       std::span<const std::byte> game, Region region);
std::string encode_base64(std::string_view bytes);

}
