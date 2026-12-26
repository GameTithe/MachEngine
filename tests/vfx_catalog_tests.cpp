#include "engine/assets/vfx_catalog.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <iostream>

namespace fs = std::filesystem;
using namespace maha;

namespace {
struct Temporary {
    fs::path path = fs::temp_directory_path() / ("mach-vfx-" + kernel::Uuid::generate().str());
    ~Temporary() { std::error_code ec; fs::remove_all(path, ec); }
};

void check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}
}

int main() try {
    using modules::Json;
    Temporary project;
    const auto dir = project.path / "assets" / "vfx";
    fs::create_directories(dir);
    check(assets::read_vfx_catalog(project.path).effects.empty(), "legacy project");
    Json effect{{"schema_version", "0.1.0"}, {"duration", 1.25},
        {"nodes", Json::array({{{"id", "halo"}, {"type", "texture"}}})}};
    const auto bytes = effect.dump();
    const auto hash = modules::sha256(bytes);
    const Json entry{{"id", "heal"}, {"sha256", hash}, {"trigger", "startup"},
        {"offset", {0., 1., -.5}}, {"scale", 1}, {"loop", true}, {"enabled", true}};
    auto disabled = entry;
    disabled["enabled"] = false;
    disabled["id"] = "off";
    disabled["sha256"] = std::string(64, '0');
    const auto write = [&](const Json& entries) {
        modules::replace_file_atomically(dir / "manifest.json", Json{{"version", 1}, {"effects", entries}}.dump());
    };
    const auto reject = [&](const Json& entries) {
        write(entries);
        try { assets::read_vfx_catalog(project.path); }
        catch (const modules::ValidationError& e) { if (e.code == "E_VFX_ASSET") return; throw; }
        throw std::runtime_error("Invalid catalog accepted");
    };
    reject({entry});
    modules::replace_file_atomically(dir / (hash + ".json"), bytes);
    write({entry, disabled});
    const auto catalog = assets::read_vfx_catalog(project.path);
    check(catalog.effects.size() == 2 && catalog.documents.size() == 1, "disabled documents loaded");
    const auto stage = project.path / "package";
    assets::stage_vfx(catalog, stage);
    const auto shipped = assets::read_vfx_catalog(stage);
    check(shipped.effects == Json::array({entry}) && shipped.documents.at(hash) == bytes, "staged wrong data");
    reject({entry, entry});
    for (const auto& patch : Json::array({{{"trigger", "hit"}}, {{"trigger", "unknown"}}, {{"scale", 0}},
             {{"offset", {0, 0, 1001}}}, {{"sha256", "../attack"}}, {{"id", ""}}, {{"enabled", "true"}}})) {
        auto bad = entry;
        bad.update(patch);
        reject({bad});
    }
    for (const auto& params : Json::array({{{"path", "external.png"}}, {{"source","file"}},
            {{"source", {{"value","file"}}}}, {{"width", 2048}, {"frames", 64}}, {{"height", -1}}})) {
        effect["nodes"][0]["parameters"] = params;
        const auto invalid = effect.dump();
        auto bad = entry;
        const auto digest = modules::sha256(invalid);
        bad["sha256"] = digest;
        modules::replace_file_atomically(dir / (digest + ".json"), invalid);
        reject({bad});
    }
    modules::replace_file_atomically(dir / (hash + ".json"), "{}");
    reject({entry});
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
