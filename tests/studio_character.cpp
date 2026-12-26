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
