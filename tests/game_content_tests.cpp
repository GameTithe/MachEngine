#include "apps/player/game_content.hpp"
#include "engine/commands/project.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace maha;
using modules::Json;
using runtime::GameContent;
namespace fs = std::filesystem;

void check(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

void same_world(const kernel::Mat4& actual, const kernel::Mat4& expected)
{
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            check(std::abs(actual.rows[i][j] - expected.rows[i][j]) < 1e-8, "Changed authored world transform");
}

void run(const fs::path& source, const fs::path& project)
{
    const auto manifest = commands::create_project(project, source / "presets/action.third_person.toon.preset.json",
        modules::load_catalog(source / "modules"));
    auto scene = Json::parse(std::ifstream(project / "primitive.scene.json"));
    const auto mesh = scene.at("entities").at(0).at("components").at("mesh_renderer").at("asset_id").get<std::string>();
    const auto record = Json::parse(std::ifstream(project / ".maha/assets/records" / (mesh + ".json")));
    const auto& key = record.at("key");
    std::array<std::string, 12> ids;
    for (auto& id : ids) id = kernel::Uuid::generate().str();
    const auto entity = [&](int i, int parent, std::string_view asset = {}) {
        Json transform{{"translation", {0.1 * i, 0.2 + 0.5 * i, 0.2 * i}}, {"rotation", {0., 0., 0.6, 0.8}},
                       {"scale", {1 + i * 0.02, 1 + i * 0.1, 1 + i * 0.025}}};
        Json components{{"transform", transform}};
        if (!asset.empty()) components["mesh_renderer"] = {{"asset_id", asset}, {"color", {0.2, 0.3, 0.4, 0.5}}};
        return Json{{"id", ids[i]}, {"parent", parent < 0 ? Json(nullptr) : Json(ids[parent])}, {"components", components}};
    };
    // Deliberately place children before parents, with empty and renderable intermediate nodes.
    scene["entities"] = {entity(8, 7, "builtin.triangle"), entity(4, 3, "builtin.cube"), entity(2, 1),
        entity(1, 0, mesh), entity(0, -1), entity(3, 2, mesh), entity(5, 2, mesh), entity(6, 5, mesh),
        entity(7, 6), entity(9, -1, mesh), entity(10, 9, "builtin.cube")};
    Json doc{{"schema_version", 1}, {"mode", "studio"}, {"revision", 42}, {"project_id", manifest.at("project_id")},
             {"bindings", manifest.at("bindings")}, {"toon", manifest.at("settings").value("toon", Json::object())},
             {"scene", scene}, {"assets", {{mesh, key}}},
             {"game", {{"values", Json::object()}, {"roles", Json::object()}}}};
    const auto file = project / ".maha/runtime/game.maha.json";
    fs::create_directories(file.parent_path());
    const auto load = [&] {
        std::ofstream(file, std::ios::binary) << doc.dump();
        return GameContent::load(file);
    };
    const auto unbound = load();
    auto& roles = doc["game"]["roles"];
    roles["hero"] = {{"entity", ids[1]}, {"required", true}, {"original_key", key}};
    roles["target"] = {{"entity", ids[5]}, {"required", true}, {"original_key", key}};
    roles["optional"] = {{"entity", ids[11]}, {"required", false}, {"original_key", key}};
    const auto bound = load();
    check(bound.roles.size() == 2 && bound.roles[0].role == "hero" && bound.roles[1].role == "target",
        "Missing or unexpected role");

    const auto check_mesh = [&](const auto& meshes, int i, const kernel::Mat4& world) {
        std::size_t count{};
        for (const auto& ref : unbound.environment.mesh_draws) {
            if (ref.entity->str() != ids[i]) continue;
            const auto& draw = meshes.at(count++);
            check(draw.entity == ref.entity && draw.tint == ref.tint && draw.primitive == ref.primitive &&
                draw.cooked_node == ref.cooked_node && draw.asset->content_id == ref.asset->content_id &&
                bool(draw.pose) == bool(ref.pose), "Changed cooked mesh draw");
            same_world(draw.world * world, ref.world);
        }
        check(count != 0 && count == meshes.size(), "Unexpected mesh ownership");
    };
    const auto check_primitive = [&](const auto& draws, int i, const kernel::Mat4& world) {
        check(draws.size() == 1 && draws[0].entity->str() == ids[i], "Unexpected primitive ownership");
        for (const auto& ref : unbound.environment.draws) {
            if (ref.entity != draws[0].entity) continue;
            check(draws[0].color == ref.color && draws[0].mesh == ref.mesh, "Changed primitive draw");
            same_world(draws[0].world * world, ref.world);
            return;
        }
        throw std::runtime_error("Missing authored primitive");
    };
    for (std::size_t i = 0; i < bound.roles.size(); ++i) {
        const auto& role = bound.roles[i];
        check(role.original, "Lost original mesh identity");
        check_mesh(role.parts, i ? 5 : 1, role.world);
        check_mesh(role.children.mesh_draws, i ? 6 : 3, role.world);
        check_primitive(role.children.draws, i ? 8 : 4, role.world);
    }
    check_mesh(bound.environment.mesh_draws, 9, kernel::Mat4::identity());
    check_primitive(bound.environment.draws, 10, kernel::Mat4::identity());

    const auto rejected = [&](std::string_view reason) {
        try {
            load();
        } catch (const std::exception& error) {
            if (std::string_view(error.what()).contains(reason)) return;
            throw;
        }
        throw std::runtime_error("Accepted invalid game content");
    };
    roles["optional"]["required"] = true;
    rejected("Missing game object");
    roles["optional"] = roles.at("hero");
    rejected("Duplicate game binding");
    roles.erase("optional");
    doc["assets"][mesh] = std::string(64, '0');
    rejected("E_SCENE_ASSET");
    doc["assets"][mesh] = key;
    std::ofstream(project / ".maha/assets/objects" / key.get<std::string>() / "asset.json", std::ios::app) << ' ';
    rejected("content hashes");
}
} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) return 2;
    const auto root = fs::temp_directory_path() / ("mach-game-content-" + kernel::Uuid::generate().str());
    try {
        run(argv[1], root);
        fs::remove_all(root);
        std::cout << "Native game role hierarchy and asset verification passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::error_code ignored;
        fs::remove_all(root, ignored);
        return 1;
    }
}
