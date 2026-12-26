#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include <array>
#include <filesystem>
#include <vector>

namespace maha::studio::preview {
namespace fs = std::filesystem;
using Float2 = std::array<float, 2>;
using Float3 = std::array<float, 3>;
using Float4 = std::array<float, 4>;

struct Vertex {
    Float3 position, normal;
    Float4 tangent, color;
    Float2 uv0, uv1;
};
struct Batch {
    unsigned first{}, count{};
    contracts::RenderMaterial material;
};

struct Stamp {
    fs::path file;
    fs::file_time_type written;
    std::uintmax_t size{};
    bool changed() const;
};

struct Info {
    Float3 center{};
    float radius{};
    std::vector<Stamp> sources;
    std::vector<std::pair<Float3, Float3>> bones;
    unsigned triangles{}, parts{}, textures{}, texture_size{}, display_texture_size{};
    std::size_t texture_bytes{};
    bool has_uv{};
};

struct Model {
    Info info;
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Batch> batches;
    std::vector<contracts::RenderTexture> textures;
};

struct Image {
    contracts::RenderTexture pixels;
    Stamp source;
};

Model load_model(const fs::path& file, unsigned max_texture);
Image load_image(const fs::path& file, unsigned max_size);
}
