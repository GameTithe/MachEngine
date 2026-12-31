#include "engine/commands/authoring.hpp"
#include "engine/commands/native_game.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <fstream>
#include <iostream>
#include <limits>
#include <source_location>

namespace {
namespace fs = std::filesystem;
using namespace maha;
using namespace maha::commands;

void check(bool ok, std::string_view message)
{
    if (!ok) throw std::runtime_error(std::string(message));
}

template<class Command>
void rejected(Command run, std::string_view code = "E_GAME_DATA", std::string_view key = {},
              std::source_location where = std::source_location::current())
{
    try {
        run();
    } catch (const modules::ValidationError& error) {
        if (error.code == code && (key.empty() || error.location == "/settings/project_sections/studio.game/data/" +
            std::string(key))) return;
        throw std::runtime_error("Unexpected " + error.code + " at " + error.location + " on line " +
                                 std::to_string(where.line()));
    }
    throw std::runtime_error("Expected " + std::string(code) + " on line " + std::to_string(where.line()));
}

constexpr auto hero = "aaaa0000-0000-4000-8000-000000000001";
constexpr auto prop = "bbbb0000-0000-4000-8000-000000000002";

Json project()
{
    auto data = Json::parse(R"({
        "target": "MyGame_2",
        "fields": [
            {"key":"time","label":"시간","group":"경기","type":"integer","min":5,"max":120,"default":30},
            {"key":"speed","label":"속도","group":"경기","type":"number","min":0,"max":5.5,"default":4.35},
            {"key":"hud","label":"표시","group":"화면","type":"boolean","default":true},
            {"key":"weapon","label":"무기","group":"장비","type":"choice","options":["검","창"],"default":0},
            {"key":"color","label":"색상","group":"화면","type":"color","default":16777215},
            {"key":"score","label":"점수","group":"게임 코드","type":"luau","default":"return function(f) return 0 end"}
        ],
        "values": {"time":10,"speed":1,"hud":false,"weapon":1,"color":0,"score":"return function(f) return 1 end"}
    })");
    data["roles"]["hero"] = {{"entity", hero}, {"required", true}, {"original_key", std::string(64, 'a')}};
    data["roles"]["prop.0"] = {{"entity", prop}, {"required", false}, {"original_key", std::string(64, 'b')}};
    Json manifest{{"name", "테스트"}, {"project_id", "12345678-abcd-4000-8000-123456789abc"},
                  {"bindings", Json::object()}, {"preset", {{"id", "unsupported"}}}};
    auto& sections = manifest["settings"]["project_sections"];
    sections["studio.other"] = {{"version", 1}, {"data", {{"time", 45}}}};
    sections["studio.game"] = {{"version", 1}, {"data", std::move(data)}};
    return manifest;
}

void schema()
{
    Json empty = Json::object();
    check(!native_game(empty), "Missing settings should keep the standard Player");
    empty["settings"] = Json::object();
    check(!native_game(empty), "Missing project sections should keep the standard Player");
    auto manifest = project();
    auto& sections = manifest["settings"]["project_sections"];
    auto entry = sections.at("studio.game");
    sections.erase("studio.game");
    check(!native_game(manifest), "Unrelated sections selected a native Player");
    rejected([&] { edit_game_value(manifest, "time", 5); });
    for (const auto& change : Json::array({Json{{"version", 2}}, Json{{"version", 1.0}},
                                           Json{{"data", nullptr}}, Json{{"trusted", true}}})) {
        sections["studio.game"] = entry;
        sections["studio.game"].update(change);
        rejected([&] { native_game(manifest); });
    }
    sections["studio.game"] = entry;
    check(native_game(manifest) == &sections.at("studio.game").at("data"), "Game lookup returned wrong section");
    auto data = *native_game(manifest);
    validate_game_data(data);
    data["roles"]["hero"]["ground"] = {{"min_scale", 0.5}, {"max_scale", 2.0}};
    validate_game_data(data);
    for (bool right : {true, false}) {
        data["positive_x_right"] = right;
        validate_game_data(data);
    }
    const auto invalid = [&](std::string path, Json value,
                             std::source_location where = std::source_location::current()) {
        auto copy = data;
        copy[Json::json_pointer(path)] = std::move(value);
        rejected([&] { validate_game_data(copy); }, "E_GAME_DATA", {}, where);
    };
    invalid("/positive_x_right", 1);
    invalid("/trusted", true);
    invalid("/target", "../game");
    invalid("/target", "--build");
    invalid("/target", std::string(65, 'a'));
    invalid("/fields/1/key", "time");
    invalid("/fields/0/label", "시간##id");
    invalid("/fields/1/group", "bad\nlabel");
    invalid("/fields/2/type", "text");
    invalid("/fields/0/min", 1.0);
    invalid("/fields/0/max", 5);
    invalid("/fields/1/min", 6);
    invalid("/fields/1/max", 1e10);
    invalid("/fields/0/default", 4);
    invalid("/fields/3/options", Json::array());
    invalid("/fields/3/options/1", "");
    invalid("/fields/4/default", -1);
    invalid("/fields/5/default", "");
    invalid("/values/time", 121);
    invalid("/values/extra", 30);
    for (const auto& key : {"", "_time", "1time", "a.b", "../time", "two words"}) {
        auto copy = data;
        copy["fields"][0]["key"] = key;
        copy["values"].erase("time");
        copy["values"][key] = 10;
        rejected([&] { validate_game_data(copy); });
    }
    invalid("/roles/hero/entity", "not-a-uuid");
    invalid("/roles/hero/entity", "AAAA0000-0000-4000-8000-000000000001");
    invalid("/roles/prop.0/entity", hero);
    invalid("/roles/prop.0/required", 0);
    invalid("/roles/prop.0/original_key", std::string(64, 'g'));
    invalid("/roles/prop.0/extra", 1);
    invalid("/roles/hero/ground/min_scale", 0);
    invalid("/roles/hero/ground/max_scale", 0.25);
    invalid("/roles/hero/ground/unknown", true);
    invalid("/roles/hero/ground", nullptr);
    auto missing = data;
    missing["values"].erase("time");
    missing["values"]["other"] = 5;
    rejected([&] { validate_game_data(missing); });
    missing = data;
    missing["roles"]["prop/0"] = missing["roles"]["prop.0"];
    missing["roles"].erase("prop.0");
    rejected([&] { validate_game_data(missing); });

    auto& options = data["fields"][3]["options"];
    while (options.size() < 128) options.push_back("weapon" + std::to_string(options.size()));
    const auto add_field = [&] {
        auto field = data.at("fields").at(2);
        const auto key = "hud" + std::to_string(data.at("fields").size());
        field["key"] = key;
        data["fields"].push_back(std::move(field));
        data["values"][key] = true;
    };
    while (data.at("fields").size() < 128) add_field();
    validate_game_data(data);
    invalid("/fields/3/options/-", "overflow");
    add_field();
    rejected([&] { validate_game_data(data); });
}

void edits()
{
    auto manifest = project();
    const auto accept = [&](const std::string& key, const Json& value) {
        auto expected = manifest;
        expected["settings"]["project_sections"]["studio.game"]["data"]["values"][key] = value;
        edit_game_value(manifest, key, value);
        validate_game_data(*native_game(manifest));
        check(manifest.dump() == expected.dump(), "Edit changed another value, schema, or section");
    };
    accept("time", 5);
    accept("time", 120);
    accept("speed", 0);
    accept("speed", 5.5);
    accept("hud", true);
    accept("weapon", 0);
    accept("color", 0xffffff);
    accept("score", std::string(8192, 'x'));
    const auto before = manifest.dump();
    const auto forbid = [&](const std::string& key, const Json& value,
                            std::source_location where = std::source_location::current()) {
        rejected([&] { edit_game_value(manifest, key, value); }, "E_GAME_DATA", key, where);
        check(manifest.dump() == before, "Rejected edit changed the project");
    };
    forbid("missing", true);
    forbid("time", 4);
    forbid("time", 121);
    forbid("time", 30.0);
    forbid("speed", "1");
    forbid("speed", 5.51);
    forbid("speed", std::numeric_limits<double>::infinity());
    forbid("speed", std::numeric_limits<double>::quiet_NaN());
    forbid("hud", 1);
    forbid("weapon", -1);
    forbid("weapon", 2);
    forbid("weapon", 0.0);
    forbid("color", -1);
    forbid("color", 0x1000000);
    forbid("color", "#ffffff");
    forbid("score", false);
    forbid("score", "");
    forbid("score", std::string(8193, 'x'));
    forbid("score", std::string("a\0b", 3));
}

Json scene()
{
    const Json mesh{{"mesh_renderer", {{"asset_id", "builtin.cube"}}}};
    return {{"entities", Json::array({Json{{"id", hero}, {"components", mesh}},
                                      Json{{"id", prop}, {"components", mesh}}})}};
}

void roles()
{
    const auto manifest = project();
    const auto before = manifest.dump();
    const auto& data = *native_game(manifest);
    const auto& settings = manifest.at("settings");
    auto document = scene();
    auto& entities = document.at("entities");
    validate_game_roles(data, document);
    rejected([&] { check_entity_removal(entities, settings, hero); }, "E_ENTITY_REFERENCED");
    entities[0]["parent"] = prop;
    rejected([&] { check_entity_removal(entities, settings, prop); }, "E_ENTITY_REFERENCED");
    entities[0].erase("parent");
    check_entity_removal(entities, settings, prop);
    entities.erase(1);
    validate_game_roles(data, document);
    check(manifest.dump() == before, "Optional role must survive deletion for Undo");
    entities[0]["components"].erase("mesh_renderer");
    rejected([&] { validate_game_roles(data, document); }, "E_GAME_DATA", "hero");
    entities = scene().at("entities");
    entities.erase(0);
    rejected([&] { validate_game_roles(data, document); }, "E_GAME_DATA", "hero");
}

std::string read(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    check(input.good(), "Source file disappeared");
    return {std::istreambuf_iterator<char>(input), {}};
}

void access_checks(const fs::path& root)
{
    const ProjectSnapshot active{project(), 23};
    const auto bytes = active.document.dump(2) + "\n";
    const auto scene_bytes = scene().dump(2) + "\n";
    const Json lock = Json::object();
    bool progress = false;
    const auto step = [&](BuildStep) { progress = true; };
    const auto untrusted = [&](NativeAccess access) {
        rejected([&] { prepare_game(root, active.document, lock, active.revision, access, step); }, "E_GAME_TRUST");
        rejected([&] { play_game(root, active, lock, {}, {}, access); }, "E_GAME_TRUST");
        rejected([&] { export_game(root, {}, active, access, step); }, "E_GAME_TRUST");
        check(!progress, "Untrusted project started a build");
    };
    untrusted({});
    check(!fs::exists(root), "Untrusted request created a project directory");

    check(fs::create_directory(root), "Cannot create test project");
    const auto manifest = root / "project.maha.json";
    const auto source = root / "primitive.scene.json";
    modules::create_file_atomically(manifest, bytes);
    modules::create_file_atomically(source, scene_bytes);
    untrusted({.hidden = true, .software_dx12 = true, .gpu_debug = true});
    const auto missing = inspect_game(root, active, lock);
    check(missing.build.is_null() && missing.verification.at("verified") == false, "Missing build was verified");
    check(!fs::exists(root / ".maha") && !fs::exists(root / "out") && !fs::exists(root / "Exports"),
          "Untrusted request or inspection created output directories");

    const NativeAccess trusted{.trusted = true};
    rejected([&] { prepare_game(root, active.document, lock, active.revision, trusted, step); }, "E_PROFILE");
    rejected([&] { export_game(root, {}, active, trusted, step); }, "E_PROFILE");
    rejected([&] { play_game(root, active, lock, {}, {}, trusted); }, "E_PLAY_MODE");
    const StudioRun stale{&progress, active.revision - 1, {}};
    rejected([&] { play_game(root, active, lock, {}, stale, trusted); }, "E_PLAY_MODE");
    check(!progress && !fs::exists(root / ".maha"), "Invalid input reached build preparation");

    check(fs::create_directory(root / ".maha"), "Cannot create test receipt directory");
    const auto receipt = root / ".maha/build.json";
    const auto old = Json{{"native_game", 1}, {"revision", active.revision - 1}}.dump();
    modules::create_file_atomically(receipt, old);
    rejected([&] { inspect_game(root, active, lock); }, "E_BUILD_STALE");
    const StudioRun current{&progress, active.revision, {}};
    rejected([&] { play_game(root, active, lock, Json::parse(old), current, trusted); }, "E_BUILD_STALE");
    check(read(manifest) == bytes && read(source) == scene_bytes && read(receipt) == old &&
          active.document.dump(2) + "\n" == bytes, "Failed validation changed project sources or receipt");
    check(!fs::exists(root / ".maha/runtime") && !fs::exists(root / "out") && !fs::exists(root / "Exports"),
          "Failed validation created runtime, build or export files");
}
}

int main()
{
    try {
        schema();
        edits();
        roles();
        const auto temp = fs::canonical(fs::temp_directory_path());
        const auto root = temp / ("maha-native-game-" + kernel::Uuid::generate().str());
        access_checks(root);
        check(fs::canonical(root).parent_path() == temp, "Unexpected test directory");
        fs::remove_all(root);
        std::cout << "Native game schema, edits, roles, access and stale builds passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
