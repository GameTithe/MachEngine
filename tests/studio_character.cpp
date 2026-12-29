#include "apps/studio/character_python.hpp"
#include "apps/studio/document.hpp"
#include "engine/commands/assetdb.hpp"
#include "engine/commands/project.hpp"
#include "engine/kernel/kernel.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace maha;
using namespace maha::studio;

void check(bool value, std::string_view message)
{
    if (!value) throw std::runtime_error(std::string(message));
}

void test()
{
    const auto id = kernel::Uuid::generate().str();
    const auto root = fs::current_path() / ("studio-character-" + id.substr(0, 8));
    const auto project = root / "Project";
    fs::create_directories(root);
    const auto venv = root / "MachAI/.venv/Scripts/python.exe";
    const auto system_python = root / "Python 3/python.exe";
    fs::create_directories(venv.parent_path());
    fs::create_directories(system_python.parent_path());
    const auto paths = L".;\"" + system_python.parent_path().wstring() + L"\"";
    std::ofstream(system_python).close();
    check(character_python({}, root, paths).empty(), "Empty Windows Python alias should be skipped");
    std::ofstream(system_python) << "python";
    check(character_python({}, root, paths) == system_python, "PATH interpreter not found");
    std::ofstream(venv) << "python";
    check(character_python({}, root, paths) == venv, "MachAI venv should override PATH");
    check(character_python(system_python, root, paths) == system_python, "Configured Python not used");
    check(character_python("python.exe", root, paths).empty(), "Relative override should fail closed");
    check(character_python({}, {}, L".;;").empty(), "Relative PATH entries should not run");
    auto catalog = modules::load_catalog(fs::u8path(MAHA_SOURCE_ROOT) / "modules");
    commands::create_project(project, preset_file("action.third_person.toon"), catalog);
    const auto initial = Document::load(project, catalog);
    const auto fixtures = fs::u8path(MAHA_SOURCE_ROOT) / "tests/fixtures/assets";
    for (const auto& entry : fs::directory_iterator(fixtures))
        fs::copy(entry.path(), project / entry.path().filename(), fs::copy_options::overwrite_existing);
    const auto imported = commands::reimport_asset(project, {
        {"source", "triangle.gltf"}, {"variants", "variants.json"}, {"style", "toon"}, {"target", "windows-x64"}});
    const auto asset_id = imported.at("asset_id").get<std::string>();
    auto document = Document::load(project, catalog, initial.current.selected);
    check(document.saved.at("assets").size() == initial.saved.at("assets").size() + 1,
          "Externally registered model was not visible after refresh");

    auto toon = document.current;
    toon.change(project, catalog, {{"op","toon_settings"},{"field","ambient"},{"value",0.6}});
    check(toon.project.at("settings").at("toon").at("ambient") == 0.6, "Toon light draft was not updated");
    document.accept(std::move(toon), "toon_settings");
    auto previous = document.past.back();
    document.accept(std::move(previous), "undo");
    check(!document.current.project.at("settings").contains("toon"), "Undo did not restore Toon settings");
    auto invalid_toon = document.current;
    bool invalid{};
    try {
        invalid_toon.change(project, catalog, {{"op","toon_settings"},{"field","ambient"},{"value",1.1}});
    } catch (const modules::ValidationError& error) {
        invalid = error.code == "E_RENDER_TOON_SETTINGS";
    }
    check(invalid, "Out-of-range Toon setting was accepted");

    auto placed = document.current;
    placed.change(project, catalog, {{"op","scene"},{"field","create_asset"},
        {"value",{{"asset_id",asset_id},{"translation",{2,0,0}}}}});
    const auto placed_id = placed.selected;
    const auto* entity = find_entity(placed.scene, placed_id);
    check(entity && entity->at("components").at("mesh_renderer").at("asset_id") == asset_id,
          "Registered model was not placed into the draft scene");
    check(entity->at("name") == "Model", "New model placement should not assume a character asset");
    document.accept(std::move(placed), "scene");
    auto reverted = document.past.back();
    document.accept(std::move(reverted), "undo");
    check(!find_entity(document.current.scene, placed_id), "Undo did not remove the placed model");
    auto redone = document.future.back();
    document.accept(std::move(redone), "redo");
    check(find_entity(document.current.scene, placed_id), "Redo did not restore the placed model");

    auto unknown = document.current;
    invalid = false;
    try {
        unknown.change(project, catalog, {{"op","scene"},{"field","create_asset"},
            {"value",{{"asset_id",id},{"translation",{0,0,0}}}}});
    } catch (const modules::ValidationError& error) {
        invalid = error.code == "E_ASSET_STALE";
    }
    check(invalid, "Unregistered model was accepted");
    constexpr auto player = "73000000-0000-4000-8000-000000000001";
    const auto equip = [&](const Json& model, const Json& weapon) {
        return Json{{"op","scene"},{"field","loadout"},{"entity",player},{"value",{{"model",model},{"weapon",weapon}}}};
    };
    auto equipped = document.current;
    invalid = false;
    try {
        equipped.change(project, catalog, equip(asset_id,id));
    } catch (const modules::ValidationError& error) {
        if (error.code != "E_ASSET_STALE") throw;
        invalid = true;
    }
    check(invalid, "Accepted an unregistered weapon");
    check(equipped.same_data(document.current), "Invalid weapon changed the player model");
    equipped.change(project, catalog, equip(asset_id,asset_id));
    const auto& presentation = equipped.project.at("settings").at("character_presentation");
    const auto weapon = presentation.at("loadout").at("weapon").get<std::string>();
    const auto* hand = find_entity(equipped.scene, weapon);
    check(hand && hand->at("parent") == player && hand->at("components").at("mesh_renderer").at("asset_id") == asset_id,
          "Weapon was not attached to the player");
    const auto& body = find_entity(equipped.scene, player)->at("components");
    check(body.contains("character_motor") && body.contains("collider") && body.at("mesh_renderer").at("asset_id") == asset_id,
          "Changing the player model lost gameplay components");
    check(presentation.at("head_sections").empty(), "New avatar inherited a foreign head node");
    document.accept(std::move(equipped), "scene");
    auto seed = document.current;
    seed.change(project,catalog,equip("74000000-0000-4000-8000-000000000001",nullptr));
    check(find_entity(seed.scene,weapon)->at("components").at("transform").at("translation") ==
              Json::array({0.375,0.32,0.925}), "Switching to the arena avatar did not adjust its default grip");
    check(seed.project.at("settings").at("character_presentation").at("head_sections").size() == 1,
          "Arena avatar did not recover its first-person head section");
    auto replace = document.current;
    replace.change(project,catalog,{{"op","scene"},{"field","translation"},{"entity",weapon},{"value",{1,2,3}}});
    replace.change(project,catalog,equip(nullptr,"74000000-0000-4000-8000-000000000001"));
    const auto& attached = find_entity(replace.scene,weapon)->at("components");
    check(replace.scene.at("entities").size() == document.current.scene.at("entities").size() &&
          attached.at("transform").at("translation") == Json::array({1,2,3}) &&
          attached.at("mesh_renderer").at("asset_id") == "74000000-0000-4000-8000-000000000001",
          "Weapon swap duplicated an attachment or reset its authored grip");
    replace.change(project,catalog,{{"op","scene"},{"field","delete"},{"entity",weapon},{"value",true}});
    check(!find_entity(replace.scene,weapon) &&
          replace.project.at("settings").at("character_presentation").at("loadout").at("weapon").is_null(),
          "Removing the held model left a dangling attachment");
    auto unequipped = document.past.back();
    document.accept(std::move(unequipped), "undo");
    check(!find_entity(document.current.scene,weapon) &&
          !document.current.project.at("settings").at("character_presentation").contains("loadout"),
          "Undo left a partial loadout");
    fs::remove_all(root);
}
}

int main()
{
    try {
        test();
        std::cout << "Studio character authoring passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
