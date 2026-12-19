#pragma once

#include "engine/render/dx12_compositor.hpp"
#include <imgui.h>
#include <filesystem>
#include <memory>
#include <string>

namespace maha::studio {

class Compositor final : public render::Dx12Compositor {
public:
    Compositor();
    ~Compositor() override;
    void initialize(ID3D12Device*, ID3D12CommandQueue*, unsigned) override;
    void record(ID3D12GraphicsCommandList*, ID3D12Resource*, ID3D12Resource*, unsigned) override;
    void resized();
    ImTextureID texture() const;
    bool capture_ui{};
private:
    struct Data;
    std::unique_ptr<Data> data_;
};

std::string png_from_bmp(const std::filesystem::path&);
std::string encode_base64(std::string_view bytes);

}
