#include "engine/commands/prefab.hpp"

#include "engine/commands/authoring.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/player_profile.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <set>

namespace maha::commands {
namespace fs = std::filesystem;
namespace {

using modules::ValidationError;
using Objects = std::map<std::string, const Json*, std::less<>>;

constexpr std::array fields{
    std::pair{"name", "/name"},
    std::pair{"translation", "/components/transform/translation"},
    std::pair{"rotation", "/components/transform/rotation"},
    std::pair{"scale", "/components/transform/scale"},
    std::pair{"color", "/components/mesh_renderer/color"},
    std::pair{"asset_id", "/components/mesh_renderer/asset_id"},
};

std::string path_of(std::string_view field)
{
    for (auto [key, path] : fields) if (key == field) return path;
    throw ValidationError("E_PREFAB_FIELD", std::string(field), "Not an overridable prefab field");
}

std::string field_of(std::string_view path)
{
    for (auto [key, pointer] : fields) if (pointer == path) return key;
    throw ValidationError("E_PREFAB_FIELD", std::string(path), "Unknown prefab field path");
}

std::string uuid(std::string_view value)
{
    const auto id = kernel::Uuid::parse(value);
    if (!id || id->str() != value) throw ValidationError("E_PREFAB_ID", std::string(value), "Expected a canonical UUID");
    return id->str();
}

[[noreturn]] void malformed(std::string location = "/settings/editor/prefabs")
{
    throw ValidationError("E_PREFAB_SCHEMA", std::move(location), "Invalid prefab source, instance or override data");
}

const Json* registry(const Json& settings)
{
    if (!settings.contains("editor")) return nullptr;
    const auto& editor = settings.at("editor");
    if (!editor.is_object()) malformed("/settings/editor");
    if (!editor.contains("prefabs")) return nullptr;
    const auto& data = editor.at("prefabs");
    if (!data.is_object() || data.size() != 2 || data.value("schema_version", Json()) != 1 ||
        !data.contains("sources") || !data.at("sources").is_object()) malformed();
    return &data.at("sources");
}

Json external_settings(Json settings)
{
    if (settings.contains("editor")) settings.at("editor").erase("prefabs");
    return settings;
}

Objects indexed(const Json& scene)
{
    Objects objects;
    for (const auto& item : scene.at("entities")) {
        const auto key = uuid(item.at("id").get_ref<const std::string&>());
        if (!objects.emplace(key, &item).second)
            throw ValidationError("E_DUPLICATE", key, "Duplicate scene UUID");
    }
    return objects;
}

const Json& lookup(const Objects& scene, const std::string& id)
{
    const auto it = scene.find(id);
    if (it == scene.end())
        throw ValidationError("E_PREFAB_DELETED", id, "A linked object was removed. Restore it or detach the instance");
    return *it->second;
}

Json subtree(const Objects& scene, const std::string& root)
{
    Json objects = Json::object();
    std::vector<std::string> pending{root};
    bool visible = false;
    while (!pending.empty()) {
        const auto id = pending.back();
        pending.pop_back();
        if (objects.contains(id)) throw ValidationError("E_PREFAB_CYCLE", id, "Cyclic prefab source hierarchy");
        const auto& item = lookup(scene, id);
        const auto& components = item.at("components");
        const auto collider = components.find("collider");
        if (components.contains("character_motor") || (collider != components.end() &&
            (collider->at("layer") != "WorldStatic" || collider->at("is_trigger") != false))) {
            throw ValidationError("E_PREFAB_GAMEPLAY", id,
                "Gameplay actors and trigger bindings cannot be instanced. Duplicate the visual first");
        }
        visible |= components.contains("mesh_renderer");
        objects[id] = item;
        for (const auto& [child, entity] : scene)
            if (entity->value("parent", Json()) == id) pending.push_back(child);
    }
    if (!visible) throw ValidationError("E_PREFAB_EMPTY", root, "A prefab needs a visual object");
    return objects;
}

Json source_value(const Json& object, const std::string& path)
{
    if (path == "/name" && !object.contains("name")) return nullptr;
    const Json::json_pointer pointer(path);
    if (!object.contains(pointer))
        throw ValidationError("E_PREFAB_FIELD", object.at("id").get<std::string>() + path, "Overridden source field is missing");
    return object.at(pointer);
}

bool same_type(const Json& a, const Json& b)
{
    if (a.is_number() && b.is_number()) return true;
    if (a.type() != b.type()) return false;
    if (!a.is_array()) return true;
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!same_type(a[i], b[i])) return false;
    return true;
}

void validate_offset(const Json& offset)
{
    if (!offset.is_array() || offset.size() != 3 ||
        !std::ranges::all_of(offset, [](const Json& n) { return n.is_number() && std::isfinite(n.get<double>()); }))
        throw ValidationError("E_PREFAB_OFFSET", "/offset", "Expected three finite placement coordinates");
}

Json placed(const Json& source, const Json& instance, const std::string& source_root)
{
    auto copy = source;
    const auto id = source.at("id").get<std::string>();
    const auto& links = instance.at("links");
    copy["id"] = links.at(id);
    if (id == source_root) {
        const auto path = path_of("translation");
        if (!same_type(source_value(source, path), instance.at("offset")))
            throw ValidationError("E_PREFAB_TYPE", id + path, "The source placement must contain three coordinates");
        auto& translation = copy.at("components").at("transform").at("translation");
        const auto& offset = instance.at("offset");
        for (std::size_t i = 0; i < 3; ++i)
            translation[i] = translation[i].get<double>() + offset[i].get<double>();
    } else {
        copy["parent"] = links.at(source.at("parent").get<std::string>());
    }
    return copy;
}

Json materialize(const Json& source, const Json& instance, const std::string& root, std::uint64_t revision)
{
    auto copy = placed(source, instance, root);
    const auto id = source.at("id").get<std::string>();
    const auto& overrides = instance.at("overrides");
    if (!overrides.contains(id)) return copy;
    const auto& entries = overrides.at(id);
    if (!entries.is_object() || entries.empty()) malformed(id);
    for (const auto& [path, change] : entries.items()) {
        field_of(path);
        if (!change.is_object() || change.size() != 3 || !change.contains("base") || !change.contains("value") ||
            !change.contains("base_revision") || !change.at("base_revision").is_number_unsigned() ||
            change.at("base_revision") == 0 || change.at("base_revision") > revision) malformed(id + path);
        const auto current = source_value(source, path);
        const auto& base = change.at("base");
        const auto& value = change.at("value");
        if (path == "/name" ? !value.is_string() || (!current.is_string() && !current.is_null()) :
            !same_type(base, current) || !same_type(current, value)) {
            throw ValidationError("E_PREFAB_TYPE", id + path, "The source field type changed. Resolve the instance override first");
        }
        if (current != base)
            throw ValidationError("E_PREFAB_CONFLICT", id + path,
                "Source and instance " + copy.at("id").get<std::string>() + " changed the same field. Revert or detach first");
        copy[Json::json_pointer(path)] = value;
    }
    return copy;
}

void verify(const Objects& scene, const Json& sources, std::string_view updating = {})
{
    std::set<std::string> owned;
    const auto reserve = [&](const std::string& id) {
        if (!owned.insert(uuid(id)).second)
            throw ValidationError("E_PREFAB_CYCLE", id, "An object cannot belong to multiple prefab sources or instances");
    };
    // Diagnose duplicate ownership before comparing values, independent of UUID iteration order.
    for (const auto& source : sources) {
        for (const auto& [id, object] : source.at("objects").items()) reserve(id);
        for (const auto& instance : source.at("instances"))
            for (const auto& target : instance.at("links")) reserve(target.get_ref<const std::string&>());
    }
    for (const auto& [root, source] : sources.items()) {
        if (!source.is_object() || source.size() != 3 || !source.at("revision").is_number_unsigned() ||
            source.at("revision") == 0 || !source.at("objects").is_object() || !source.at("instances").is_object())
            malformed(root);
        const auto& objects = source.at("objects");
        const auto revision = source.at("revision").get<std::uint64_t>();
        for (const auto& [id, object] : objects.items()) {
            if (root != updating) lookup(scene, id);
            if (object.at("id") != id) malformed(id);
        }
        if (!objects.contains(root) || (root != updating && subtree(scene, root) != objects))
            throw ValidationError("E_PREFAB_STALE", root, "Source changed outside the prefab command");
        for (const auto& [instance_root, instance] : source.at("instances").items()) {
            if (!instance.is_object() || instance.size() != 3 || !instance.at("links").is_object() ||
                !instance.at("overrides").is_object()) malformed(instance_root);
            validate_offset(instance.at("offset"));
            const auto& links = instance.at("links");
            if (links.size() != objects.size() || links.at(root) != instance_root) malformed(instance_root);
            for (const auto& [id, entries] : instance.at("overrides").items()) {
                if (!objects.contains(id))
                    throw ValidationError("E_PREFAB_DELETED", id, "The override refers to a deleted source object");
            }
            for (const auto& [id, object] : objects.items()) {
                const auto& target = links.at(id).get_ref<const std::string&>();
                if (lookup(scene, target) != materialize(object, instance, root, revision))
                    throw ValidationError("E_PREFAB_STALE", target, "An instance changed outside the prefab command");
            }
            if (subtree(scene, instance_root).size() != objects.size())
                throw ValidationError("E_PREFAB_STRUCTURE", instance_root, "Detach before editing the instance hierarchy");
        }
    }
}

void remove_linked(const fs::path& root, Json& scene, const Json& external, std::set<std::string> pending)
{
    while (!pending.empty()) {
        auto leaves = pending;
        for (const auto& entity : scene.at("entities")) {
            const auto& id = entity.at("id").get_ref<const std::string&>();
            if (pending.contains(id) && entity.contains("parent") && entity.at("parent").is_string())
                leaves.erase(entity.at("parent").get<std::string>());
        }
        if (leaves.empty()) throw ValidationError("E_PREFAB_CYCLE", "/parent", "Cyclic instance hierarchy");
        for (const auto& leaf : leaves) {
            scene = edit_scene(root, scene, external, leaf, "delete", true);
            pending.erase(leaf);
        }
    }
}

// A source edit first reconciles stable links and overrides on a private copy. A single conflict rejects the draft.
void refresh(const fs::path& root, Json& scene, const Json& external, const std::string& source_root, Json& source)
{
    const auto live = indexed(scene);
    for (const auto& instance : source.at("instances"))
        for (const auto& [id, entries] : instance.at("overrides").items()) lookup(live, id);
    // Reapply may observe a source removed outside edit_scene, before any reference checks ran.
    for (const auto& [id, object] : source.at("objects").items())
        if (!live.contains(id)) check_entity_removal(scene.at("entities"), external, id);
    auto objects = subtree(live, source_root);
    auto revision = source.at("revision").get<std::uint64_t>();
    if (objects != source.at("objects")) ++revision;
    for (auto& instance : source.at("instances")) {
        auto& links = instance.at("links");
        std::set<std::string> removed;
        for (auto it = links.begin(); it != links.end();) {
            if (objects.contains(it.key())) {
                ++it;
                continue;
            }
            if (instance.at("overrides").contains(it.key()))
                throw ValidationError("E_PREFAB_DELETED", it.key(), "Revert or detach the instance before removing the overridden object");
            removed.insert(it.value().get<std::string>());
            it = links.erase(it);
        }
        for (const auto& [id, object] : objects.items()) {
            if (!links.contains(id)) links[id] = kernel::Uuid::generate().str();
        }
        auto& entities = scene.at("entities");
        for (const auto& [id, object] : objects.items()) {
            auto copy = materialize(object, instance, source_root, revision);
            auto found = std::ranges::find_if(entities, [&](const auto& item) { return item.at("id") == copy.at("id"); });
            if (found == entities.end()) entities.push_back(std::move(copy));
            else *found = std::move(copy);
        }
        // Reparent surviving children before checking references to removed parents.
        remove_linked(root, scene, external, std::move(removed));
    }
    source["objects"] = std::move(objects);
    source["revision"] = revision;
}

void remove_source(Json& settings, const std::string& id)
{
    auto& editor = settings.at("editor");
    auto& sources = editor.at("prefabs").at("sources");
    if (!sources.at(id).at("instances").empty())
        throw ValidationError("E_ENTITY_REFERENCED", id, "Detach or remove every instance before removing its source");
    sources.erase(id);
    if (sources.empty()) editor.erase("prefabs");
    if (editor.empty()) settings.erase("editor");
}

void clear_override(Json& changes, const std::string& id, const std::string& path)
{
    if (!changes.contains(id)) return;
    changes.at(id).erase(path);
    if (changes.at(id).empty()) changes.erase(id);
}

void apply_override(const fs::path& root, Json& scene, const Json& settings, Json& source,
                    const std::string& source_root, const std::string& instance_root,
                    const std::string& id, const std::string& path)
{
    const auto& selected = source.at("instances").at(instance_root);
    auto value = selected.at("overrides").at(id).at(path).at("value");
    const auto field = field_of(path);
    if (id == source_root && field == "translation") {
        // The original placement belongs to the instance, not the reusable source.
        for (std::size_t i = 0; i < 3; ++i)
            value[i] = value[i].get<double>() - selected.at("offset")[i].get<double>();
    }
    scene = edit_scene(root, scene, settings, id, field, value);
    const auto& updated = lookup(indexed(scene), id);
    const auto next_revision = source.at("revision").get<std::uint64_t>() + 1;
    for (auto& [sibling, instance] : source.at("instances").items()) {
        auto& changes = instance.at("overrides");
        if (!changes.contains(id) || !changes.at(id).contains(path)) continue;
        auto& change = changes.at(id).at(path);
        if (sibling == instance_root || change.at("value") == source_value(placed(updated, instance, source_root), path)) {
            clear_override(changes, id, path);
        } else {
            // Only an explicit promotion may keep a sibling's edit against a new source value.
            change["base"] = value;
            change["base_revision"] = next_revision;
        }
    }
}

void edit_override(const fs::path& root, Json& scene, const Json& settings, const Json& info, Json& source,
                   const std::string& entity, std::string_view action, const Json& value)
{
    const auto root_id = info.at("root").get<std::string>();
    const auto source_root = info.at("source_root").get<std::string>();
    const auto id = info.at("source").get<std::string>();
    const auto& object = source.at("objects").at(id);
    auto& instance = source.at("instances").at(root_id);
    auto& overrides = instance.at("overrides");
    if (action == "revert" || action == "apply_override") {
        if (action == "revert" && value.is_null()) overrides.erase(id);
        else {
            if (!value.is_string()) throw ValidationError("E_PREFAB_FIELD", entity, "Expected an overridden field name");
            const auto path = path_of(value.get_ref<const std::string&>());
            if (!overrides.contains(id) || !overrides.at(id).contains(path))
                throw ValidationError("E_PREFAB_FIELD", entity, "No override on this field");
            if (action == "apply_override") apply_override(root, scene, settings, source, source_root, root_id, id, path);
            else clear_override(overrides, id, path);
        }
        refresh(root, scene, settings, source_root, source);
        return;
    }
    const auto path = path_of(action);
    scene = edit_scene(root, scene, settings, entity, action, value);
    if (source_value(placed(object, instance, source_root), path) == value) {
        clear_override(overrides, id, path);
    } else {
        overrides[id][path] = {{"base_revision", source.at("revision")},
            {"base", source_value(object, path)}, {"value", value}};
    }
}

std::string apply(const fs::path& root, Json& scene, Json& settings, const std::string& entity,
                  std::string_view action, const Json& value)
{
    const auto info = prefab_info(settings, entity);
    const auto external = external_settings(settings);
    if (action == "create") {
        if (!value.is_null()) throw ValidationError("E_ARGUMENT", "--value", "Creating a source takes no value");
        if (!info.is_null()) throw ValidationError("E_PREFAB_CYCLE", entity, "This object is already a source or instance");
        auto objects = subtree(indexed(scene), entity);
        auto& data = settings["editor"]["prefabs"];
        if (data.is_null()) data = {{"schema_version", 1}, {"sources", Json::object()}};
        data.at("sources")[entity] = {{"revision", std::uint64_t{1}}, {"objects", std::move(objects)},
            {"instances", Json::object()}};
        return entity;
    }
    if (action == "instantiate" || action == "reapply") {
        if (info.is_null() || info.at("role") != "source" || info.at("root") != entity)
            throw ValidationError("E_PREFAB_SOURCE", entity, "Choose a prefab source root");
        auto& source = settings["editor"]["prefabs"]["sources"].at(entity);
        std::string result = entity;
        if (action == "instantiate") {
            const auto offset = value.is_null() ? Json{1.5, 0, 0} : value;
            validate_offset(offset);
            result = kernel::Uuid::generate().str();
            source.at("instances")[result] = {{"links", {{entity, result}}}, {"overrides", Json::object()}, {"offset", offset}};
        } else if (!value.is_null()) {
            throw ValidationError("E_ARGUMENT", "--value", "Reapplying a source takes no value");
        }
        refresh(root, scene, external, entity, source);
        return result;
    }
    if (action == "detach" && !info.is_null() && info.at("role") == "source") {
        if (info.at("root") != entity)
            throw ValidationError("E_PREFAB_STRUCTURE", entity, "Choose the source root to detach this hierarchy");
        if (!value.is_null()) throw ValidationError("E_ARGUMENT", "--value", "Detaching a source takes no value");
        remove_source(settings, entity);
        return entity;
    }
    if (!info.is_null() && info.at("role") == "instance") {
        auto& source = settings["editor"]["prefabs"]["sources"].at(info.at("source_root").get<std::string>());
        if (action == "duplicate") {
            // Mesh duplication must not insert an unlinked child into the instance hierarchy.
            const auto group = info.at("root").get<std::string>();
            const auto parent = lookup(indexed(scene), group).value("parent", Json(nullptr));
            scene = edit_scene(root, scene, external, entity, action, value);
            const auto copy = uuid(value.get_ref<const std::string&>());
            if (entity != group) scene = edit_scene(root, scene, external, copy, "parent", parent);
            return copy;
        }
        if (action == "detach" || action == "delete") {
            if (info.at("root") != entity)
                throw ValidationError("E_PREFAB_STRUCTURE", entity, "Choose the root to detach or remove the instance");
            auto& instances = source.at("instances");
            if (action == "delete") {
                if (value != true) throw ValidationError("E_ARGUMENT", "--value", "Expected true to delete the instance");
                std::set<std::string> removed;
                for (const auto& id : instances.at(entity).at("links")) removed.insert(id.get<std::string>());
                remove_linked(root, scene, external, std::move(removed));
            } else if (!value.is_null()) {
                throw ValidationError("E_ARGUMENT", "--value", "Detaching an instance takes no value");
            }
            instances.erase(entity);
            return action == "delete" ? "" : entity;
        }
        edit_override(root, scene, external, info, source, entity, action, value);
        return entity;
    }
    if (action == "apply_override" || action == "revert")
        throw ValidationError("E_PREFAB_INSTANCE", entity, "Choose an instance with an override");

    std::string source_root = info.is_null() ? "" : info.at("source_root").get<std::string>();
    if (action == "parent") {
        const auto target = value.is_string() ? prefab_info(settings, value.get_ref<const std::string&>()) : Json();
        if (!target.is_null()) {
            const auto next_root = target.at("source_root").get<std::string>();
            if (target.at("role") == "instance" || (!source_root.empty() && source_root != next_root))
                throw ValidationError("E_PREFAB_CYCLE", entity, "Prefab hierarchies cannot contain other instances or sources");
            source_root = next_root;
        } else if (!source_root.empty() && entity != source_root) {
            throw ValidationError("E_PREFAB_STRUCTURE", entity, "A source child must remain in the source hierarchy");
        }
    }
    if (action == "delete" && !source_root.empty()) {
        const auto& source = settings.at("editor").at("prefabs").at("sources").at(source_root);
        for (const auto& instance : source.at("instances"))
            if (instance.at("overrides").contains(entity))
                throw ValidationError("E_PREFAB_DELETED", entity, "Revert or detach before removing the overridden object");
    }
    scene = edit_scene(root, scene, external, entity, action, value);
    if (!source_root.empty()) {
        if (action == "delete" && entity == source_root) {
            remove_source(settings, source_root);
        } else {
            auto& source = settings.at("editor").at("prefabs").at("sources").at(source_root);
            refresh(root, scene, external, source_root, source);
        }
    }
    if (action == "delete") return {};
    return action == "duplicate" ? value.get<std::string>() : entity;
}

}

Json prefab_info(const Json& settings, std::string_view entity)
{
    const auto* sources = registry(settings);
    if (!sources) return nullptr;
    for (const auto& [root, source] : sources->items()) {
        Json instances = Json::array();
        for (const auto& [id, instance] : source.at("instances").items()) instances.push_back(id);
        const auto describe = [&](const std::string& owner_root, const std::string& id) {
            return Json{{"role", owner_root == root ? "source" : "instance"}, {"root", owner_root},
                {"source", id}, {"source_root", root}, {"revision", source.at("revision")},
                {"overrides", Json::array()}, {"instances", instances}};
        };
        if (source.at("objects").contains(entity)) {
            auto info = describe(root, std::string(entity));
            info["linked_overrides"] = Json::array();
            for (const auto& [instance_id, instance] : source.at("instances").items()) {
                for (const auto& [id, changes] : instance.at("overrides").items()) {
                    if (entity != root && id != entity) continue;
                    Json keys = Json::array();
                    for (const auto& [path, change] : changes.items()) keys.push_back(field_of(path));
                    info.at("linked_overrides").push_back({{"entity", instance.at("links").at(id)}, {"root", instance_id},
                        {"source", id}, {"fields", std::move(keys)}});
                }
            }
            return info;
        }
        for (const auto& [instance_id, instance] : source.at("instances").items()) {
            for (const auto& [id, target] : instance.at("links").items()) {
                if (target.get_ref<const std::string&>() != entity) continue;
                auto info = describe(instance_id, id);
                info["override_details"] = Json::array();
                if (instance.at("overrides").contains(id)) {
                    const auto inherited = placed(source.at("objects").at(id), instance, root);
                    for (const auto& [path, change] : instance.at("overrides").at(id).items()) {
                        const auto field = field_of(path);
                        info.at("overrides").push_back(field);
                        info.at("override_details").push_back({{"field", field}, {"path", path}, {"base_revision", change.at("base_revision")},
                            {"base", change.at("base")}, {"inherited", source_value(inherited, path)}, {"value", change.at("value")}});
                    }
                }
                return info;
            }
        }
    }
    return nullptr;
}

void validate_prefabs(const Json& scene, const Json& settings)
{
    try {
        if (const auto* sources = registry(settings)) verify(indexed(scene), *sources);
    } catch (const Json::exception&) {
        malformed();
    }
}

std::string edit_prefab(const fs::path& root, Json& scene, Json& settings, std::string_view entity,
                        std::string_view action, const Json& value)
{
    try {
        if (const auto* sources = registry(settings))
            verify(indexed(scene), *sources, action == "reapply" ? entity : std::string_view{});
        auto edited = scene;
        auto candidate = settings;
        const auto selected = apply(root, edited, candidate, uuid(entity), action, value);
        validate_prefabs(edited, candidate);
        scene = std::move(edited);
        settings = std::move(candidate);
        return selected;
    } catch (const Json::exception&) {
        malformed();
    }
}

Json plan_prefab(const fs::path& root, const modules::Catalog& catalog, std::string_view entity,
                 std::string_view action, const Json& value)
{
    const auto active = snapshot_project(root);
    auto candidate = active.document;
    if (!modules::is_action_profile(candidate.at("preset").at("id").get_ref<const std::string&>()))
        throw ValidationError("E_PROFILE", "/preset", "Prefab edits require an action profile");
    std::ifstream input(action_scene(root, candidate), std::ios::binary);
    const auto original = Json::parse(input);
    auto edited = original;
    edit_prefab(root, edited, candidate.at("settings"), entity, action, value);
    return plan_draft(root, catalog, active, original, edited, std::move(candidate));
}

}
