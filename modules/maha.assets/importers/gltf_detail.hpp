#pragma once

#include "modules/maha.assets/importers/gltf.hpp"

#include <cgltf.h>

#include <map>
#include <list>
#include <vector>

namespace maha::assets::detail {

using modules::Json;
namespace fs = std::filesystem;

constexpr std::uintmax_t max_input_bytes = 64 * 1024 * 1024;
constexpr std::size_t max_elements = 1024 * 1024;

[[noreturn]] void fail(std::string_view code, std::string_view path, std::string_view message);

class Inputs {
public:
    Inputs(const fs::path& root, const fs::path& source, FileCheck check)
        : root_(root), source_(source), check_(check) {}

    std::string_view uri(std::string_view raw, std::string_view* mime = nullptr);
    Json dependencies() const;

private:
    fs::path root_;
    fs::path source_;
    FileCheck check_;
    std::map<fs::path, std::string> files_;
    std::list<std::string> embedded_;
    std::size_t total_{};
};

std::vector<float> values(const cgltf_accessor& accessor, std::string_view path);
Json cook_materials(const cgltf_data& data, Inputs& inputs, const Json& variants, std::string_view style, ImportedAsset& output);
Json cook_meshes(const cgltf_data& data, const Json& materials);
Json cook_skins(const cgltf_data& data);
Json cook_nodes(const cgltf_data& data, const Json& meshes, const Json& skins);
Json rest_transform(const cgltf_node& node, std::string_view path);
void validate_animation_modes(const cgltf_data& data);
Json cook_animation(const cgltf_data& data, const Json& nodes, const Json& skins);

}
