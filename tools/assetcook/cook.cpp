#include "tools/assetcook/cook.hpp"

#include "engine/modules/resolver.hpp"
#include "engine/world/world.hpp"
#include "modules/maha.assets/importers/gltf.hpp"

#include <Windows.h>

#include <algorithm>

namespace maha::assets {
namespace {

using modules::Json;
namespace fs = std::filesystem;

constexpr std::uintmax_t max_source_bytes = 64 * 1024 * 1024;
constexpr std::uintmax_t max_metadata_bytes = 128 * 1024 * 1024;
constexpr std::uintmax_t max_ready_bytes = 64 * 1024;
constexpr std::uintmax_t max_pixels_bytes = 128 * 1024 * 1024;

[[noreturn]] void fail(std::string_view code, const fs::path& path, std::string_view message)
{
    throw modules::ValidationError(std::string(code), path_text(path), std::string(message));
}

void ordinary(const fs::path& path, bool directory)
{
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || static_cast<bool>(attributes & FILE_ATTRIBUTE_DIRECTORY) != directory) {
        fail("E_ASSET_CACHE", path, "Asset cache path has an unexpected file type");
    }
}

void ensure_directory(const fs::path& path)
{
    std::error_code error;
    fs::create_directory(path, error);
    if (error) fail("E_ASSET_CACHE", path, "Cannot create asset cache directory");
    ordinary(path, true);
}

bool sha256_text(std::string_view value)
{
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

class CacheLease {
public:
    explicit CacheLease(const fs::path& path)
    {
        file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) {
            fail(GetLastError() == ERROR_SHARING_VIOLATION ? "E_ASSET_BUSY" : "E_ASSET_CACHE", path,
                "Cannot obtain exclusive asset cache access");
        }
        BY_HANDLE_FILE_INFORMATION details{};
        if (!GetFileInformationByHandle(file_, &details)
            || (details.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
            CloseHandle(file_);
            fail("E_ASSET_CACHE", path, "Asset cache lease must be a regular file");
        }
    }

    ~CacheLease() { CloseHandle(file_); }
    CacheLease(const CacheLease&) = delete;
    CacheLease& operator=(const CacheLease&) = delete;

private:
    HANDLE file_{INVALID_HANDLE_VALUE};
};

class AssetCache {
public:
    explicit AssetCache(const fs::path& project)
    {
        std::error_code error;
        root = fs::canonical(project, error);
        if (error || !fs::is_directory(root)) fail("E_ASSET_PATH", project, "Expected an existing project directory");
        const auto metadata = root / ".maha";
        ensure_directory(metadata);
        directory = metadata / "assets";
        ensure_directory(directory);
        records = directory / "records";
        objects = directory / "objects";
        ensure_directory(records);
        ensure_directory(objects);
    }

    fs::path record(std::string_view id) const { return records / fs::u8path(std::string(id) + ".json"); }

    fs::path root;
    fs::path directory;
    fs::path records;
    fs::path objects;
};

bool same_source(const fs::path& left, const fs::path& right)
{
    return _wcsicmp(left.c_str(), right.c_str()) == 0;
}

std::string decoder_build()
{
    wchar_t directory[MAX_PATH]{};
    const auto length = GetSystemDirectoryW(directory, MAX_PATH);
    if (!length || length >= MAX_PATH) fail("E_ASSET_TEXTURE", {}, "Cannot locate the Windows image codec");
    return modules::sha256(read_file(fs::path(directory) / "windowscodecs.dll", max_source_bytes));
}

fs::path source_path(const AssetCache& cache, const fs::path& path)
{
    const auto source = project_file(cache.root, path);
    const auto relative_to_cache = source.lexically_relative(cache.directory);
    if (!relative_to_cache.empty() && *relative_to_cache.begin() != "..") {
        fail("E_ASSET_PATH", path, "Source assets must be outside the managed asset cache");
    }
    return source;
}

Json read_json(const fs::path& path, std::uintmax_t limit)
{
    ordinary(path, false);
    return Json::parse(read_file(path, limit));
}

Json read_record(const AssetCache& cache, std::string_view asset_id)
{
    const auto path = cache.record(asset_id);
    auto record = read_json(path, max_ready_bytes);
    if (!record.is_object() || record.value("schema_version", 0) != 1 || record.value("status", "") != "ready"
        || record.value("asset_id", "") != asset_id || !sha256_text(record.value("key", ""))
        || !sha256_text(record.value("asset_sha256", "")) || !sha256_text(record.value("pixels_sha256", ""))
        || record.value("source", "").empty()) {
        fail("E_ASSET_CACHE", path, "Invalid ready asset record");
    }
    return record;
}

std::string choose_id(const AssetCache& cache, const fs::path& source, const std::optional<std::string>& supplied)
{
    std::optional<std::string> selected;
    if (supplied) {
        const auto parsed = kernel::Uuid::parse(*supplied);
        if (!parsed) fail("E_ASSET_ID", cache.records, "Expected a valid registered asset UUID");
        selected = parsed->str();
        if (!fs::exists(cache.record(*selected))) fail("E_ASSET_ID", cache.records, "Asset UUID is not registered in this project");
    }
    std::optional<std::string> owner;
    for (const auto& entry : fs::directory_iterator(cache.records)) {
        if (entry.path().extension() != ".json") continue;
        const auto id = path_text(entry.path().stem());
        const auto parsed = kernel::Uuid::parse(id);
        if (!parsed || parsed->str() != id) fail("E_ASSET_ID", entry.path(), "Invalid registered asset UUID");
        const auto record = read_record(cache, id);
        if (same_source(fs::u8path(record.at("source").get<std::string>()), source)) {
            if (owner || (selected && *selected != id)) fail("E_ASSET_ID", entry.path(), "Source is already registered to another asset");
            owner = id;
        }
    }
    if (selected) return *selected;
    if (owner) return *owner;
    std::string generated;
    do {
        generated = kernel::Uuid::generate().str();
    } while (fs::exists(cache.record(generated)));
    return generated;
}

void verify_object(const fs::path& path, std::string_view asset_hash, std::string_view pixels_hash)
{
    ordinary(path, true);
    const auto asset = path / "asset.json";
    const auto pixels = path / "textures.rgba";
    ordinary(asset, false);
    ordinary(pixels, false);
    if (modules::sha256(read_file(asset, max_metadata_bytes)) != asset_hash
        || modules::sha256(read_file(pixels, max_pixels_bytes)) != pixels_hash) {
        fail("E_ASSET_CACHE", path, "Cooked artifact does not match its recorded content hashes");
    }
}

class Stage {
public:
    explicit Stage(const fs::path& directory) : directory(directory / (".stage-" + kernel::Uuid::generate().str()))
    {
        if (!fs::create_directory(this->directory)) fail("E_ASSET_CACHE", this->directory, "Cannot create asset staging area");
    }

    ~Stage()
    {
        std::error_code error;
        fs::remove(directory / "asset.json", error);
        fs::remove(directory / "textures.rgba", error);
        fs::remove(directory, error);
    }

    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;

    const fs::path directory;
};

} // namespace

Json cook(const CookRequest& request)
{
    if (request.style != "pbr" && request.style != "toon") fail("E_ASSET_STYLE", request.source, "Expected pbr or toon");
    if (request.target != "windows-x64" && request.target != "windows-x64-development" && request.target != "windows-x64-shipping") {
        fail("E_ASSET_TARGET", request.source, "Expected a Windows x64 target profile");
    }
    const AssetCache cache(request.project);
    const CacheLease lease(cache.directory / "cook.lock");
    const auto source = source_path(cache, request.source);
    const auto relative_source = source.lexically_relative(cache.root);
    const auto asset_id = choose_id(cache, relative_source, request.asset_id);
    const auto source_data = read_file(source, max_source_bytes);
    Json variants{{"schema_version", 1}, {"materials", Json::array()}};
    Json variants_input = nullptr;
    if (!request.variants.empty()) {
        const auto variant_path = source_path(cache, request.variants);
        const auto variant_bytes = read_file(variant_path, max_ready_bytes);
        variants = modules::parse_document(variant_bytes, modules::DocumentKind::material_variants, path_text(variant_path));
        variants_input = {{"sha256", modules::sha256(variant_bytes)}, {"settings", variants}};
    }

    auto imported = import_gltf(cache.root, source, source_data, variants, request.style);
    Json inputs = {
        {"source_sha256", modules::sha256(source_data)}, {"dependencies", imported.dependencies},
        {"settings", {{"style", request.style}, {"target", request.target}, {"material_variants", variants_input}}},
        {"importer", {{"version", 1}, {"implementation_sha256", MAHA_ASSET_IMPORTER_SHA256}, {"cgltf_revision", MAHA_CGLTF_REVISION}}},
        {"module", {{"id", "maha.assets"}, {"version", MAHA_ASSET_MODULE_VERSION}}},
        {"style_version", MAHA_MATERIAL_SCHEMA_SHA256},
    };
    if (!imported.pixels.empty()) inputs["importer"]["wic_sha256"] = decoder_build();
    const auto key = modules::sha256(inputs.dump());
    const auto object = cache.objects / key;
    imported.document["inputs"] = inputs;
    const auto artifact_data = imported.document.dump() + '\n';
    if (artifact_data.size() > max_metadata_bytes) fail("E_ASSET_CACHE", object, "Cooked mesh data exceeds size limit");
    const auto asset_hash = modules::sha256(artifact_data);
    const auto pixels_hash = modules::sha256(imported.pixels);
    const bool cached = fs::exists(object);
    if (!cached) {
        const Stage stage(cache.objects);
        modules::replace_file_atomically(stage.directory / "asset.json", artifact_data);
        modules::replace_file_atomically(stage.directory / "textures.rgba", imported.pixels);
        modules::publish_path_no_replace(stage.directory, object);
    }
    verify_object(object, asset_hash, pixels_hash);

    Json ready{
        {"schema_version", 1}, {"status", "ready"}, {"asset_id", asset_id}, {"key", key},
        {"source", path_text(relative_source)}, {"asset_sha256", asset_hash}, {"pixels_sha256", pixels_hash},
    };
    const auto record = cache.record(asset_id);
    if (!fs::exists(record) || read_record(cache, asset_id) != ready) {
        modules::replace_file_atomically(record, ready.dump(2) + '\n');
    }
    ready["cache_hit"] = cached;
    ready["artifact"] = path_text(object / "asset.json");
    ready["textures"] = path_text(object / "textures.rgba");
    ready["record"] = path_text(record);
    return ready;
}

Json roundtrip_scene(const fs::path& project, const fs::path& source)
{
    const AssetCache cache(project);
    const CacheLease lease(cache.directory / "cook.lock");
    const auto scene_path = source_path(cache, source);
    std::map<std::string, bool> records;
    const world::AssetResolver available = [&](const kernel::Uuid& asset) {
        const auto id = asset.str();
        if (const auto found = records.find(id); found != records.end()) return found->second;
        if (!fs::exists(cache.record(id))) return records.emplace(id, false).first->second;
        const auto ready = read_record(cache, id);
        verify_object(cache.objects / ready.at("key").get<std::string>(), ready.at("asset_sha256").get<std::string>(),
            ready.at("pixels_sha256").get<std::string>());
        return records.emplace(id, true).first->second;
    };
    const auto scene = world::AuthoringWorld::load(scene_path, available);
    if (!scene) throw modules::ValidationError(scene.error().code, scene.error().path, scene.error().message);
    const auto output = cache.directory / ("roundtrip-" + kernel::Uuid::generate().str() + ".json");
    const auto saved = scene->save(output);
    if (!saved) throw modules::ValidationError(saved.error().code, saved.error().path, saved.error().message);
    const auto restored = world::AuthoringWorld::load(output, available);
    if (!restored || restored->to_json() != scene->to_json()) fail("E_ASSET_SCENE", output, "Scene changed after load-save-load");
    return {{"scene", path_text(output)}, {"mesh_asset_ids", records}, {"sha256", modules::sha256(read_file(output, max_metadata_bytes))}};
}

} // namespace maha::assets
