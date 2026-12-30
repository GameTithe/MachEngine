#include "engine/assets/vfx_catalog.hpp"
#include "engine/assets/ready.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <set>

namespace maha::assets {
namespace fs = std::filesystem;
using modules::Json;
namespace {

void check(bool valid, std::string_view id, std::string_view reason)
{
    if (!valid) throw modules::ValidationError("E_VFX_ASSET", std::string(id), std::string(reason));
}

unsigned bounded(const Json& parameters, const char* key, unsigned fallback, unsigned limit)
{
    if (!parameters.contains(key)) return fallback;
    const auto& value = parameters.at(key);
    check(value.is_number_integer() && value > 0 && value <= limit, key, "Invalid VFX resource limit");
    return value.get<unsigned>();
}

void validate_source(const Json& effect, const std::string& id)
{
    check(effect.at("schema_version") == "0.1.0" && effect.at("duration").is_number() &&
          effect.at("duration") > 0 && effect.at("duration") <= 120, id, "Invalid AetherFX version or duration");
    const auto& nodes = effect.at("nodes");
    check(nodes.is_array() && !nodes.empty() && nodes.size() <= 256, id, "Expected 1..256 VFX nodes");
    const auto empty = Json::object();
    std::map<std::string, std::string> types;
    std::size_t particles{}, pixels{};
    for (const auto& node : nodes) {
        const auto type = node.at("type").get<std::string>();
        check(types.emplace(node.at("id").get<std::string>(), type).second, id, "Duplicate VFX node id");
        const auto& p = node.contains("parameters") ? node.at("parameters") : empty;
        check(p.is_object() && !p.contains("path"), id, "VFX assets must be self-contained");
        if (type == "texture") {
            check(p.value("source", "procedural") == "procedural", id, "Expected procedural texture");
            const auto width = bounded(p, "width", 256, 2048) * bounded(p, "frames", 1, 64);
            pixels += width * bounded(p, "height", 256, 2048);
            check(width <= 8192 && pixels <= 4194304, id, "VFX texture budget exceeded");
        } else if (type == "mesh") {
            check(p.value("source", "primitive") == "primitive", id, "Expected procedural mesh");
            bounded(p, "segments", 24, 64);
            bounded(p, "variants", 1, 8);
        } else if (type == "particle_system") {
            particles += bounded(p, "max_particles", 10000, 65536);
            check(particles <= 65536, id, "VFX particle budget exceeded");
        }
    }
    // AetherFX applies controls at compile time, after we have checked resource sizes.
    if (effect.contains("controls")) for (const auto& control : effect.at("controls")) {
        if (!control.contains("bindings")) continue;
        for (const auto& binding : control.at("bindings")) {
            const auto type = types.find(binding.at("node").get<std::string>());
            if (type == types.end()) continue;
            const auto& key = binding.at("parameter");
            check(!(type->second == "texture" && (key == "width" || key == "height" || key == "frames")) &&
                  !(type->second == "mesh" && (key == "segments" || key == "variants")) &&
                  !(type->second == "particle_system" && key == "max_particles"), id, "Variable VFX resource budget");
        }
    }
}

bool id_character(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

}

VfxCatalog read_vfx_catalog(const fs::path& project, const Json& settings)
{
    const auto directory = project / "assets" / "vfx";
    const auto manifest = directory / "manifest.json";
    const bool stored = ordinary_path(directory.parent_path(), true) && ordinary_path(directory, true);
    VfxCatalog result;
    try {
        auto& effects = result.effects;
        if (stored && ordinary_path(manifest, false)) {
            const auto catalog = Json::parse(read_file(manifest, 65536));
            effects = catalog.at("effects");
            check(catalog.at("version") == 1 && effects.is_array() && effects.size() <= 32,
                  path_text(manifest), "Invalid VFX manifest version or count");
        }
        // Generated bindings belong to the project revision, so undo never rewrites the artist's manifest.
        const auto authored = effects.size();
        if (settings.contains("combat") && settings.at("combat").contains("effects")) {
            const auto& extra = settings.at("combat").at("effects");
            check(stored && extra.is_array() && extra.size() <= 5, "combat.effects", "Invalid player effects");
            result.project_bindings = extra.size();
            effects.insert(effects.end(), extra.begin(), extra.end());
        }
        std::set<std::string> ids;
        std::set<std::string> slots;
        for (std::size_t i = 0; i < effects.size(); ++i) {
            const auto& entry = effects.at(i);
            const auto id = entry.at("id").get<std::string>();
            const auto hash = entry.at("sha256").get<std::string>();
            check(!id.empty() && id.size() <= 64 && std::ranges::all_of(id, id_character) && ids.insert(id).second &&
                digest_text(hash), path_text(manifest), "Invalid VFX id, duplicate id or digest");
            const auto& trigger = entry.at("trigger");
            if (i >= authored) {
                check((trigger == "startup" || trigger == "player_attack_started" || trigger == "player_hit" ||
                    trigger == "player_death" || trigger == "player_slash") && entry.at("enabled") == true &&
                    slots.insert(trigger.get<std::string>()).second, id, "Invalid or duplicate player effect");
            } else {
                check(trigger == "startup" || trigger == "attack_started" || trigger == "hit" || trigger == "death",
                      id, "Invalid VFX trigger");
            }
            check(entry.size() == 7 && entry.at("enabled").is_boolean() && entry.at("loop").is_boolean() &&
                  (trigger == "startup" || !entry.at("loop").get<bool>()), id, "Invalid VFX binding");
            const auto& offset = entry.at("offset");
            const auto& scale = entry.at("scale");
            check(offset.is_array() && offset.size() == 3 && std::ranges::all_of(offset, [](const Json& v) {
                  return v.is_number() && v >= -1000 && v <= 1000;
            }) && scale.is_number() && scale >= .01 && scale <= 100., id, "Invalid VFX transform");
            if (!entry.at("enabled").get<bool>() || result.documents.contains(hash)) continue;
            const auto path = directory / (hash + ".json");
            check(ordinary_path(path, false), id, "Missing VFX document");
            auto bytes = read_file(path, 4 * 1024 * 1024);
            check(modules::sha256(bytes) == hash, id, "VFX document changed after publication");
            validate_source(Json::parse(bytes), id);
            result.documents.emplace(hash, std::move(bytes));
        }
    } catch (const Json::exception& error) {
        throw modules::ValidationError("E_VFX_ASSET", path_text(manifest), error.what());
    }
    return result;
}

Json VfxCatalog::active_manifest() const
{
    Json active = Json::array();
    for (const auto& entry : effects) if (entry.at("enabled").get<bool>()) active.push_back(entry);
    return {{"version", 1}, {"effects", std::move(active)}};
}

void stage_vfx(const VfxCatalog& catalog, const fs::path& stage)
{
    if (catalog.documents.empty()) return;
    const auto directory = stage / "assets" / "vfx";
    fs::create_directories(directory);
    for (const auto& [hash, bytes] : catalog.documents)
        modules::create_file_atomically(directory / (hash + ".json"), bytes);
    auto staged = catalog.active_manifest();
    // Player-specific bindings are already in the packaged session.
    auto& entries = staged.at("effects");
    entries.erase(entries.end() - catalog.project_bindings, entries.end());
    modules::create_file_atomically(directory / "manifest.json", staged.dump(2) + '\n');
}

}
