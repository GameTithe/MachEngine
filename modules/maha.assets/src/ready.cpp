#include "engine/assets/ready.hpp"
#include "engine/modules/resolver.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <fstream>

namespace maha::assets {
namespace fs = std::filesystem;
namespace {

[[noreturn]] void invalid(const fs::path& path, std::string message)
{
    throw modules::ValidationError("E_ASSET_CACHE", path_text(path), std::move(message));
}

bool ordinary_path(const fs::path& path, bool directory)
{
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND) return false;
        invalid(path, "Cannot read asset cache path");
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || static_cast<bool>(attributes & FILE_ATTRIBUTE_DIRECTORY) != directory) {
        invalid(path, "Asset cache path has an unexpected file type");
    }
    return true;
}

bool digest_text(std::string_view value)
{
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

}

std::string path_text(const fs::path& path)
{
    const auto utf8 = path.generic_u8string();
    return {utf8.begin(), utf8.end()};
}

std::string read_file(const fs::path& path, std::uintmax_t limit)
{
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error || size > limit) {
        throw modules::ValidationError("E_ASSET_IO", path_text(path), "Cannot read file within asset limits");
    }
    std::ifstream stream(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), char{});
    if (!stream || !stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))
        || stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
        throw modules::ValidationError("E_ASSET_IO", path_text(path), "File changed or could not be read");
    }
    return bytes;
}

std::optional<ReadyAsset> read_ready_asset(const fs::path& project, kernel::Uuid id)
{
    const auto metadata = project / ".maha";
    const auto directory = metadata / "assets";
    const auto records = directory / "records";
    const auto asset_id = id.str();
    const auto record_path = records / (asset_id + ".json");
    if (!ordinary_path(metadata, true) || !ordinary_path(directory, true)
        || !ordinary_path(records, true) || !ordinary_path(record_path, false)) return {};
    try {
        auto record = modules::Json::parse(read_file(record_path, max_ready_bytes));
        if (!record.is_object() || record.value("schema_version", 0) != 1 || record.value("status", "") != "ready"
            || record.value("asset_id", "") != asset_id || !digest_text(record.value("key", ""))
            || !digest_text(record.value("asset_sha256", "")) || !digest_text(record.value("pixels_sha256", ""))
            || record.value("source", "").empty()) {
            invalid(record_path, "Invalid ready asset record");
        }
        const auto objects = directory / "objects";
        const auto object = objects / record.at("key").get_ref<const std::string&>();
        const auto asset_path = object / "asset.json";
        const auto pixels_path = object / "textures.rgba";
        if (!ordinary_path(objects, true) || !ordinary_path(object, true)
            || !ordinary_path(asset_path, false) || !ordinary_path(pixels_path, false)) {
            invalid(object, "Ready asset is missing its cooked artifact");
        }
        const auto bytes = read_file(asset_path, max_metadata_bytes);
        auto pixels = read_file(pixels_path, max_pixels_bytes);
        if (modules::sha256(bytes) != record.at("asset_sha256").get_ref<const std::string&>()
            || modules::sha256(pixels) != record.at("pixels_sha256").get_ref<const std::string&>()) {
            invalid(object, "Cooked artifact does not match its recorded content hashes");
        }
        auto cooked = modules::Json::parse(bytes);
        if (!cooked.is_object() || cooked.value("schema_version", 0) != 1) {
            invalid(asset_path, "Unsupported cooked asset version");
        }
        return ReadyAsset{std::move(record), std::move(cooked), std::move(pixels)};
    } catch (const modules::Json::exception& error) {
        invalid(record_path, error.what());
    }
}

}
