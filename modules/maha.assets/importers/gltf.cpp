#define CGLTF_IMPLEMENTATION
#include "modules/maha.assets/importers/gltf_detail.hpp"

#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <memory>

namespace maha::assets {

namespace fs = std::filesystem;

std::string path_text(const fs::path& path)
{
    const auto utf8 = path.generic_u8string();
    return {utf8.begin(), utf8.end()};
}

namespace {

bool within(const fs::path& root, const fs::path& candidate)
{
    const auto ends = std::ranges::mismatch(root, candidate, [](const auto& left, const auto& right) {
        return _wcsicmp(left.c_str(), right.c_str()) == 0;
    });
    return ends.in1 == root.end();
}

} // namespace

fs::path project_file(const fs::path& root, const fs::path& file)
{
    const auto requested = (file.is_absolute() ? file : root / file).lexically_normal();
    if (!within(root, requested)) detail::fail("E_ASSET_PATH", path_text(file), "Path is outside the project");
    std::error_code error;
    const auto canonical = fs::canonical(requested, error);
    if (error) detail::fail("E_ASSET_DEPENDENCY", path_text(file), "File is missing or cannot be resolved");
    if (!within(root, canonical)) detail::fail("E_ASSET_PATH", path_text(file), "File resolves outside the project");
    if (!fs::is_regular_file(canonical, error) || error) detail::fail("E_ASSET_DEPENDENCY", path_text(file), "Expected a regular file");
    return canonical;
}

std::string read_file(const fs::path& file, std::uintmax_t limit)
{
    std::error_code error;
    const auto size = fs::file_size(file, error);
    if (error || size > limit) detail::fail("E_ASSET_IO", path_text(file), "Cannot read file within cook limits");
    std::ifstream stream(file, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), char{});
    if (!stream || !stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))
        || stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
        detail::fail("E_ASSET_IO", path_text(file), "File changed or could not be read");
    }
    return bytes;
}

namespace detail {

[[noreturn]] void fail(std::string_view code, std::string_view path, std::string_view message)
{
    throw modules::ValidationError(std::string(code), std::string(path), std::string(message));
}

namespace {

int digit(char value)
{
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::string decode_path(std::string_view uri)
{
    std::string result;
    for (std::size_t i = 0; i < uri.size(); ++i) {
        auto value = static_cast<unsigned char>(uri[i]);
        if (value == '%') {
            if (i + 2 >= uri.size() || digit(uri[i + 1]) < 0 || digit(uri[i + 2]) < 0) {
                fail("E_ASSET_PATH", uri, "Invalid URI percent encoding");
            }
            value = static_cast<unsigned char>(16 * digit(uri[i + 1]) + digit(uri[i + 2]));
            i += 2;
        }
        if (value < 32 || value == 127 || value == ':' || value == '\\' || value == '?' || value == '#') {
            fail("E_ASSET_PATH", uri, "Only local relative file URIs are supported");
        }
        result.push_back(static_cast<char>(value));
    }
    if (result.empty() || result.front() == '/') fail("E_ASSET_PATH", uri, "Only local relative file URIs are supported");
    return result;
}

std::string base64(std::string_view encoded, std::string_view source)
{
    if (encoded.empty() || encoded.size() % 4 || encoded.size() > max_input_bytes) {
        fail("E_ASSET_DATA", source, "Invalid or oversized base64 data URI");
    }
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string bytes;
    bytes.reserve(encoded.size() / 4 * 3);
    for (std::size_t i = 0; i < encoded.size(); i += 4) {
        const auto digits = encoded.substr(i, 4);
        const auto first = alphabet.find(digits[0]);
        const auto second = alphabet.find(digits[1]);
        const bool pad2 = digits[2] == '=';
        const bool pad1 = digits[3] == '=';
        const auto third = pad2 ? 0 : alphabet.find(digits[2]);
        const auto fourth = pad1 ? 0 : alphabet.find(digits[3]);
        if (first == alphabet.npos || second == alphabet.npos || third == alphabet.npos || fourth == alphabet.npos
            || ((pad1 || pad2) && i + 4 != encoded.size()) || (pad2 && (!pad1 || (second & 15) != 0))
            || (!pad2 && pad1 && (third & 3) != 0)) {
            fail("E_ASSET_DATA", source, "Invalid base64 data URI");
        }
        bytes.push_back(static_cast<char>((first << 2) | (second >> 4)));
        if (!pad2) bytes.push_back(static_cast<char>((second << 4) | (third >> 2)));
        if (!pad1) bytes.push_back(static_cast<char>((third << 6) | fourth));
    }
    return bytes;
}

void load_buffers(cgltf_data& data, Inputs& inputs, std::string_view label)
{
    for (std::size_t i = 0; i < data.buffers_count; ++i) {
        auto& buffer = data.buffers[i];
        if (!buffer.size || buffer.size > max_input_bytes) fail("E_ASSET_DATA", label, "Invalid buffer byte length");
        if (i == 0 && !buffer.uri && data.bin) {
            if (data.bin_size < buffer.size || data.bin_size - buffer.size > 3) {
                fail("E_ASSET_DATA", label, "GLB BIN length does not match its first buffer");
            }
            buffer.data = const_cast<void*>(data.bin);
        } else {
            if (!buffer.uri) fail("E_ASSET_DEPENDENCY", label, "Buffer has no byte source");
            const auto bytes = inputs.uri(buffer.uri);
            if (bytes.size() != buffer.size) fail("E_ASSET_DATA", label, "Buffer length does not match its byte source");
            buffer.data = const_cast<char*>(bytes.data());
        }
    }
}

void check_storage(const cgltf_data& data, std::string_view label)
{
    for (std::size_t i = 0; i < data.buffer_views_count; ++i) {
        const auto& view = data.buffer_views[i];
        if (!view.buffer || !view.size || view.offset > view.buffer->size || view.size > view.buffer->size - view.offset
            || view.stride > 252 || (view.stride && (view.stride < 4 || view.stride % 4))) {
            fail("E_ASSET_DATA", label, "Buffer view exceeds its buffer or has an invalid stride");
        }
        if (view.has_meshopt_compression && !view.buffer->data) {
            fail("E_ASSET_EXTENSION", label, "Meshopt-compressed view has no core buffer");
        }
    }
    for (std::size_t i = 0; i < data.accessors_count; ++i) {
        const auto& accessor = data.accessors[i];
        const auto component_bytes = cgltf_component_size(accessor.component_type);
        const auto element_bytes = cgltf_calc_size(accessor.type, accessor.component_type);
        if (!accessor.count || accessor.count > max_elements || !element_bytes || !component_bytes
            || accessor.stride < element_bytes || accessor.stride > 252
            || accessor.stride % component_bytes || accessor.offset > max_input_bytes || accessor.offset % component_bytes
            || (accessor.buffer_view && (accessor.buffer_view->offset + accessor.offset) % component_bytes)
            || (accessor.is_sparse && (accessor.sparse.count > accessor.count || !accessor.sparse.count
                || !accessor.sparse.indices_buffer_view || !accessor.sparse.values_buffer_view
                || accessor.sparse.indices_byte_offset > max_input_bytes
                || accessor.sparse.values_byte_offset > max_input_bytes))) {
            fail("E_ASSET_DATA", label, "Accessor dimensions, offsets, or stride are invalid");
        }
    }
}

} // namespace

std::string_view Inputs::uri(std::string_view raw, std::string_view* mime)
{
    constexpr std::size_t max_dependencies_bytes = 128 * 1024 * 1024;
    if (raw.starts_with("data:")) {
        const auto marker = raw.find(";base64,");
        if (marker == raw.npos) fail("E_ASSET_DATA", path_text(source_), "Only base64 data URIs are supported");
        const auto media = raw.substr(5, marker - 5);
        if (mime) *mime = media;
        if ((!mime && media != "application/octet-stream" && media != "application/gltf-buffer") || (mime && media.empty())) {
            fail("E_ASSET_DATA", path_text(source_), "Unexpected data URI media type");
        }
        auto bytes = base64(raw.substr(marker + 8), path_text(source_));
        if (bytes.size() > max_dependencies_bytes - total_) fail("E_ASSET_DATA", path_text(source_), "Dependency byte limit exceeded");
        total_ += bytes.size();
        return embedded_.emplace_back(std::move(bytes));
    }
    const auto file = project_file(root_, source_.parent_path() / fs::u8path(decode_path(raw)));
    const auto known = files_.find(file);
    if (known != files_.end()) return known->second;
    if (file == source_) fail("E_ASSET_DEPENDENCY", path_text(file), "Asset references itself");
    auto bytes = read_file(file, std::min<std::uintmax_t>(max_input_bytes, max_dependencies_bytes - total_));
    total_ += bytes.size();
    return files_.emplace(file, std::move(bytes)).first->second;
}

Json Inputs::dependencies() const
{
    Json dependencies = Json::array();
    for (const auto& [path, bytes] : files_) {
        dependencies.push_back({{"path", path_text(path.lexically_relative(root_))}, {"sha256", modules::sha256(bytes)}});
    }
    return dependencies;
}

std::vector<float> values(const cgltf_accessor& accessor, std::string_view path)
{
    const auto size = accessor.count * cgltf_num_components(accessor.type);
    std::vector<float> output(size);
    if (cgltf_accessor_unpack_floats(&accessor, output.data(), size) != size
        || !std::ranges::all_of(output, [](float v) { return std::isfinite(v); })) {
        fail("E_ASSET_DATA", path, "Cannot read finite accessor values");
    }
    return output;
}

} // namespace detail

ImportedAsset import_gltf(const fs::path& root, const fs::path& source, std::string_view bytes,
    const modules::Json& variants, std::string_view style)
{
    using namespace detail;
    const auto label = path_text(source.lexically_relative(root));
    const auto extension = source.extension().wstring();
    const bool binary = _wcsicmp(extension.c_str(), L".glb") == 0;
    if (!binary && _wcsicmp(extension.c_str(), L".gltf") != 0) fail("E_ASSET_FORMAT", label, "Expected .gltf or .glb");
    cgltf_options options{};
    options.type = binary ? cgltf_file_type_glb : cgltf_file_type_gltf;
    cgltf_data* parsed{};
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &parsed) != cgltf_result_success || !parsed) {
        fail("E_ASSET_FORMAT", label, "Invalid glTF or GLB envelope");
    }
    Inputs inputs(root, source);
    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(parsed, &cgltf_free);
    if (!data->asset.version || std::string_view(data->asset.version) != "2.0"
        || (data->asset.min_version && std::string_view(data->asset.min_version) != "2.0")) {
        fail("E_ASSET_FORMAT", label, "Only glTF version 2.0 is supported");
    }
    if (data->extensions_required_count) {
        fail("E_ASSET_EXTENSION", label, std::string("Unsupported required extension: ") + data->extensions_required[0]);
    }
    if (!data->meshes_count || data->meshes_count > 8192 || data->nodes_count > 8192 || data->accessors_count > 8192
        || data->images_count > 1024 || data->materials_count > 1024 || data->skins_count > 1024) {
        fail("E_ASSET_DATA", label, "Expected meshes within importer limits");
    }
    load_buffers(*data, inputs, label);
    check_storage(*data, label);
    validate_animation_modes(*data);
    if (cgltf_validate(data.get()) != cgltf_result_success) fail("E_ASSET_FORMAT", label, "glTF structural validation failed");

    ImportedAsset output;
    auto materials = cook_materials(*data, inputs, variants, style, output);
    auto meshes = cook_meshes(*data, materials);
    auto skins = cook_skins(*data);
    auto nodes = cook_nodes(*data, meshes, skins);
    output.document["animation"] = cook_animation(*data, nodes, skins);
    Json scenes = Json::array();
    for (std::size_t index = 0; index < data->scenes_count; ++index) {
        std::vector<std::size_t> roots;
        const auto& scene = data->scenes[index];
        for (std::size_t root_index = 0; root_index < scene.nodes_count; ++root_index) {
            roots.push_back(cgltf_node_index(data.get(), scene.nodes[root_index]));
        }
        scenes.push_back({{"roots", roots}});
    }
    output.document["schema_version"] = 1;
    output.document["materials"] = std::move(materials);
    output.document["meshes"] = std::move(meshes);
    output.document["skins"] = std::move(skins);
    output.document["nodes"] = std::move(nodes);
    output.document["scenes"] = std::move(scenes);
    if (data->scene) output.document["default_scene"] = cgltf_scene_index(data.get(), data->scene);
    output.dependencies = inputs.dependencies();
    return output;
}

} // namespace maha::assets
