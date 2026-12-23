#include "engine/commands/authoring.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/kernel/kernel.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using namespace maha::commands;

constexpr auto divider = "73000000-0000-4000-8000-000000000110";
constexpr auto panel = "73000000-0000-4000-8000-000000000111";
constexpr auto actor = "73000000-0000-4000-8000-000000000001";

void check(bool ok, std::string_view message)
{
    if (!ok) throw std::runtime_error(std::string(message));
}

template<class Fn>
void rejects(std::string_view code, Fn fn)
{
    try {
        fn();
    } catch (const maha::modules::ValidationError& e) {
        if (e.code == code) return;
        throw std::runtime_error("Expected " + std::string(code) + ", got " + e.code + " (" + e.what() + ")");
    }
    throw std::runtime_error("Did not reject " + std::string(code));
}

Json& object(Json& scene, const std::string& id)
{
    for (auto& entity : scene.at("entities")) if (entity.at("id") == id) return entity;
    throw std::runtime_error("Missing scene object " + id);
}

void run(const fs::path& project, const fs::path& source)
{
    const auto catalog = maha::modules::load_catalog(source / "modules");
    const auto active = snapshot_project(project);
    auto candidate = active.document;
    auto& settings = candidate.at("settings");
    std::ifstream input(action_scene(project, candidate), std::ios::binary);
    const auto original = Json::parse(input);
    auto scene = original;
    const auto edit = [&](const std::string& id, std::string_view field, const Json& value = nullptr) {
        return edit_prefab(project, scene, settings, id, field, value);
    };
    const auto info = [&](const std::string& id) { return prefab_info(settings, id); };
    const auto color = [&](const std::string& id) { return object(scene, id).at("components").at("mesh_renderer").at("color"); };
    const auto position = [&](const std::string& id) { return object(scene, id).at("components").at("transform").at("translation"); };
    rejects("E_PREFAB_GAMEPLAY", [&] { edit(actor, "create"); });
    rejects("E_ARGUMENT", [&] { edit(actor, "duplicate", 18); });
    check(scene == original && candidate == active.document, "Rejected source changed the draft");

    const auto plan = plan_prefab(project, catalog, divider, "create");
    check(edit(divider, "create") == divider, "Expected source selection");
    check(plan == plan_draft(project, catalog, active, original, scene, candidate),
        "CLI and editor source plans differ");
    check(info(panel).at("role") == "source" && info(panel).at("source_root") == divider, "Missing source child");
    rejects("E_PREFAB_CYCLE", [&] { edit(panel, "create"); });
    rejects("E_PREFAB_OFFSET", [&] { edit(divider, "instantiate", {1, 2}); });

    const auto first = edit(divider, "instantiate", {2, 0, 0});
    const auto second = edit(divider, "instantiate", {-3, 0, 0});
    const auto linked_child = [&](const std::string& root) {
        for (const auto& item : scene.at("entities"))
            if (item.at("parent") == root) return item.at("id").get<std::string>();
        throw std::runtime_error("No instanced child");
    };
    const auto a = linked_child(first), b = linked_child(second);
    check(a != panel && b != panel && a != b && info(a).at("source") == panel &&
        info(a).at("root") == first && info(divider).at("instances").size() == 2, "Prefab UUIDs are not independent");
    check(position(first)[0] == 2 && position(second)[0] == -3, "Wrong placement");
    rejects("E_PREFAB_CYCLE", [&] { edit(divider, "parent", a); });
    rejects("E_PREFAB_STRUCTURE", [&] { edit(a, "delete", true); });

    const Json tint{0.83, 0.14, 0.33, 1};
    edit(a, "color", tint);
    edit(divider, "translation", {1.0, 4.2, 1.15});
    edit(panel, "name", "Wall panel");
    check(position(first)[0] == 3 && position(second)[0] == -2, "Source motion lost placement");
    check(object(scene, a).at("name") == "Wall panel" && color(a) == tint && color(b) == color(panel),
        "Non-conflicting source edits did not preserve override");
    const auto clone = maha::kernel::Uuid::generate().str();
    check(edit(a, "duplicate", clone) == clone && info(clone).is_null() && color(clone) == tint &&
        object(scene, clone).at("parent").is_null() && position(clone)[0] == 4.5,
        "Duplicating a linked visual lost its world placement or retained a prefab link");
    edit(clone, "delete", true);
    const auto& override_entry = settings.at("editor").at("prefabs").at("sources").at(divider)
        .at("instances").at(first).at("overrides").at(panel).at("/components/mesh_renderer/color");
    check(override_entry.at("base_revision") == 1 && override_entry.at("base") == color(panel)
        && override_entry.at("value") == tint, "Missing stable override path or base revision");
    const auto old_scene = scene, old_settings = settings;
    const auto changed = info(a).at("override_details").at(0);
    check(changed.at("field") == "color" && changed.at("path") == "/components/mesh_renderer/color" &&
        changed.at("base_revision") == 1 && changed.at("inherited") == color(panel) && changed.at("value") == tint,
        "Inspector cannot compare the changed field to its inherited value");
    check(info(panel).at("linked_overrides").at(0).at("entity") == a &&
        info(divider).at("linked_overrides") == info(panel).at("linked_overrides"),
        "Cannot navigate from source to affected child instance");
    rejects("E_PREFAB_CONFLICT", [&] { edit(panel, "color", {0, 1, 0, 1}); });
    rejects("E_PREFAB_DELETED", [&] { edit(panel, "delete", true); });
    rejects("E_PREFAB_INSTANCE", [&] { edit(panel, "apply_override", "color"); });
    rejects("E_PREFAB_FIELD", [&] { edit(a, "apply_override"); });
    rejects("E_PREFAB_FIELD", [&] { edit(a, "apply_override", "name"); });
    rejects("E_PREFAB_FIELD", [&] { edit(a, "revert", "scale"); });
    rejects("E_ENTITY_REFERENCED", [&] { edit(divider, "detach"); });
    rejects("E_PREFAB_STRUCTURE", [&] { edit(panel, "detach"); });
    check(scene == old_scene && settings == old_settings, "Rejected source edit discarded the override");
    auto invalid = old_settings;
    invalid["editor"]["prefabs"]["sources"][divider]["instances"][first]["links"][panel] = b;
    rejects("E_PREFAB_CYCLE", [&] { validate_prefabs(scene, invalid); });

    const auto third = edit(divider, "instantiate", {0, 5, 0});
    const auto c = linked_child(third);
    const Json blue{0.1, 0.3, 0.8, 1};
    edit(a, "name", "First panel");
    edit(b, "color", blue);
    const auto revision = info(panel).at("revision").get<std::uint64_t>();
    edit(a, "apply_override", "color");
    check(color(panel) == tint && color(a) == tint && color(c) == tint && color(b) == blue,
        "Selective source update lost an independent color or failed to propagate");
    check(object(scene, a).at("name") == "First panel" && info(a).at("overrides") == Json{"name"} &&
        info(panel).at("revision") == revision + 1, "Promotion affected an unrelated override or revision");
    const auto sibling = info(b).at("override_details").at(0);
    check(sibling.at("base") == tint && sibling.at("value") == blue && sibling.at("base_revision") == revision + 1,
        "Sibling override was not based on the promoted value");
    rejects("E_PREFAB_CONFLICT", [&] { edit(panel, "color", {1, 1, 0, 1}); });
    edit(b, "revert", "color");
    check(color(b) == tint, "Revert did not restore the promoted source value");
    edit(first, "translation", {8, 2, 1});
    edit(second, "translation", {3, 2, 1});
    check(info(first).at("override_details").at(0).at("inherited")[0] == 3, "Inspector lost the placement offset");
    edit(first, "apply_override", "translation");
    check(position(divider) == Json{6, 2, 1} && position(first) == Json{8, 2, 1} &&
        position(second) == Json{3, 2, 1} && position(third) == Json{6, 7, 1},
        "Applying a root translation baked an instance placement into the source");
    check(info(first).at("overrides").empty() && info(second).at("overrides").empty(),
        "An override identical to the promoted value remained");
    edit(first, "translation", {9, 2, 1});
    object(scene, divider)["components"]["transform"]["translation"] = "changed type";
    const auto broken_scene = scene, preserved_settings = settings;
    rejects("E_PREFAB_TYPE", [&] { edit(divider, "reapply"); });
    check(scene == broken_scene && settings == preserved_settings, "Reapply changed a draft with a type conflict");
    scene = old_scene;
    settings = old_settings;
    const auto erase_entity = [&](const std::string& id) {
        auto& entities = scene.at("entities");
        entities.erase(std::ranges::find_if(entities, [&](const Json& item) { return item.at("id") == id; }));
    };
    erase_entity(panel);
    rejects("E_PREFAB_DELETED", [&] { edit(divider, "reapply"); });
    check(settings == old_settings && color(a) == tint, "Removing the last overridden visual discarded the override");
    scene = old_scene;
    object(scene, panel)["components"]["mesh_renderer"]["color"] = 3;
    rejects("E_PREFAB_TYPE", [&] { edit(divider, "reapply"); });
    check(settings == old_settings && color(a) == tint, "Type conflict discarded the override");
    scene = old_scene;
    std::reverse(scene["entities"].begin(), scene["entities"].end());
    object(scene, panel)["name"] = "Reapplied";
    edit(divider, "reapply");
    check(object(scene, a).at("name") == "Reapplied" && color(a) == tint, "Reapply depended on entity array order");
    edit(a, "revert", "color");
    check(color(a) == color(panel) && info(a).at("overrides").empty(), "Failed to revert override");
    edit(panel, "color", {0, 1, 0, 1});
    check(color(a) == color(panel) && color(b) == color(panel), "Source color did not propagate");

    const auto added = maha::kernel::Uuid::generate().str();
    edit(panel, "duplicate", added);
    check(info(added).at("role") == "source" && scene.at("entities").size() == original.at("entities").size() + 7,
        "New source child failed to propagate");
    const auto added_copy = settings.at("editor").at("prefabs").at("sources").at(divider)
        .at("instances").at(first).at("links").at(added);
    settings["external_reference"] = added_copy;
    const auto referenced = scene;
    rejects("E_ENTITY_REFERENCED", [&] { edit(added, "delete", true); });
    check(scene == referenced && !info(added).is_null(), "Rejected removal of a referenced copy deleted its source");
    settings.erase("external_reference");
    const auto nested = maha::kernel::Uuid::generate().str();
    edit(panel, "duplicate", nested);
    edit(nested, "parent", added);
    object(scene, nested)["parent"] = divider;
    erase_entity(added);
    settings["external_reference"] = added;
    const auto removed = scene, linked_settings = settings;
    rejects("E_ENTITY_REFERENCED", [&] { edit(divider, "reapply"); });
    check(scene == removed && settings == linked_settings, "Reapply silently dropped an externally referenced source");
    settings.erase("external_reference");
    edit(divider, "reapply");
    check(info(added).is_null() && !info(nested).is_null(), "Reapply deleted a surviving child with its parent");
    edit(nested, "delete", true);
    check(scene.at("entities").size() == original.at("entities").size() + 4, "Deleted source child survived");
    settings["external_reference"] = a;
    rejects("E_ENTITY_REFERENCED", [&] { edit(first, "delete", true); });
    settings.erase("external_reference");
    edit(first, "detach");
    check(info(a).is_null() && color(a) == color(panel), "Detach lost scene data");
    edit(second, "delete", true);
    check(info(second).is_null() && info(divider).at("instances").empty(), "Deleted instance still linked");
    const auto saved = plan_draft(project, catalog, active, original, scene, candidate);
    std::ifstream snapshot(action_scene(project, saved.at("candidate")), std::ios::binary);
    const auto persisted = Json::parse(snapshot);
    check(persisted == scene, "Plan lost the scene snapshot");
    validate_prefabs(persisted, saved.at("candidate").at("settings"));
    const auto preserved = scene;
    edit(divider, "detach");
    check(scene == preserved && candidate == active.document && info(panel).is_null(),
        "Removing the last source must preserve the hierarchy and clear only its records");
    settings["editor"]["layout"] = "saved";
    const auto unrelated = settings;
    edit(panel, "create");
    edit(a, "create");
    edit(panel, "detach");
    check(!info(a).is_null() && info(panel).is_null(), "Detaching one source removed another");
    edit(a, "delete", true);
    check(settings == unrelated, "Deleting the last source changed unrelated editor settings");
    check(snapshot_project(project).document == active.document && project_revision(project) == active.revision,
        "Planning changed active scene history");
}

}

int wmain(int argc, wchar_t** argv)
{
    try {
        check(argc == 3, "Expected fresh action project and source root");
        run(argv[1], argv[2]);
        std::cout << "Studio prefab commands passed\n";
        return 0;
    } catch (const maha::modules::ValidationError& error) {
        std::cerr << error.code << " at " << error.location << " " << error.what() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
