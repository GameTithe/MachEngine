#pragma once

#include <filesystem>
#include <memory>
#include <imgui.h>
#include <nlohmann/json_fwd.hpp>

struct ID3D12Device;
struct ID3D12DescriptorHeap;
struct ID3D12GraphicsCommandList;

namespace maha::studio {

// Thread-affine: the compositor owns this object and draws to a private render target.
class ModelPreview {
public:
    ModelPreview();
    ~ModelPreview();
    void draw(const std::filesystem::path& model, bool generating = false);
    ImTextureID image(const std::filesystem::path& file, unsigned max_size = 256);
    ImVec2 image_size(const std::filesystem::path& file, unsigned max_size = 256) const;
    nlohmann::json state() const;
    void apply(const nlohmann::json& request);
    bool fullscreen() const;

private:
    friend class Compositor;
    static constexpr unsigned descriptor_count = 512;
    void initialize(ID3D12Device*, ID3D12DescriptorHeap*, unsigned first, unsigned frame_count);
    void record(ID3D12GraphicsCommandList*, unsigned frame);

    struct Data;
    std::unique_ptr<Data> data_;
};

}
