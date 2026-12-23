#include "engine/modules/parameters.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace maha::modules {
namespace {

bool number(const Json& value)
{
    return value.is_number() && std::isfinite(value.get<double>());
}

bool integral(const Json& value)
{
    return value.is_number_integer() && value.get<double>() >= std::numeric_limits<int>::min()
        && value.get<double>() <= std::numeric_limits<int>::max();
}

// These unqualified keys are consumed directly by the existing Player or project format.
// New module-owned settings need no entry here.
struct BuiltinField {
    std::string_view key, owner, type;
};

constexpr BuiltinField builtins[]{
    {"movement_speed", "maha.move.character", "number"},
    {"damage", "maha.combat.melee", "integer"},
    {"camera_distance", "maha.camera.third_person", "number"},
    {"rotation_speed", "maha.input", "number"},
    {"movement_mode", "maha.input", "enum"},
    {"aim_mode", "maha.input", "enum"},
    {"navigation_enabled", "maha.navigation.grid", "boolean"},
    {"combat_enabled", "maha.combat.melee", "boolean"},
    {"interaction_enabled", "maha.interaction.switch", "module"}
};

bool uses_legacy_storage(std::string_view key)
{
    return key == "movement_speed" || key == "damage";
}

bool contains_id(const Json& list, const Json& id)
{
    return std::find(list.begin(), list.end(), id) != list.end();
}

void check_text(const Json& value, const std::string& path)
{
    if (value.is_object() || value.is_array()) {
        for (const auto& part : value) check_text(part, path);
    } else if (value.is_string()) {
        const auto& text = value.get_ref<const std::string&>();
        // ## is an ImGui identity suffix. Visible labels cannot carry widget IDs.
        if (text.size() > 768 || text.contains("##") || std::ranges::any_of(text, [](unsigned char ch){ return ch < 32; }))
            throw ValidationError("E_SCHEMA", path, "Invalid editor label, unit or description");
    }
}

}

const Json* runtime_fields(const Json& manifest)
{
    const auto editor = manifest.find("editor");
    if (editor == manifest.end() || !editor->contains("fields") || manifest.at("scope") != "runtime" ||
        manifest.value("implementation_status", "planned") == "planned") return nullptr;
    return &editor->at("fields");
}

bool accepts_parameter(const Json& field, const Json& value)
{
    const auto& type = field.at("type");
    if (type == "boolean" || type == "module") return value.is_boolean();
    if (type == "enum") {
        return value.is_string() && std::ranges::any_of(field.at("options"),
            [&](const Json& option){ return option.at("value") == value; });
    }
    if (type == "integer" ? !integral(value) : !number(value)) return false;
    return value.get<double>() >= field.at("min").get<double>() && value.get<double>() <= field.at("max").get<double>();
}

void validate_editor_metadata(const Json& manifest, std::string_view source)
{
    if (!manifest.contains("editor")) return;
    const auto& metadata = manifest.at("editor");
    const auto base = std::string(source) + "#/editor";
    check_text(metadata, base);
    if (metadata.contains("role") && (!metadata.contains("name") || !metadata.contains("order") ||
        !integral(metadata.at("order")))) {
        throw ValidationError("E_SCHEMA", base, "Selectable providers need a name and order");
    }
    if (metadata.contains("role")) {
        const auto contract = metadata.at("role") == "camera.primary" ? "camera.strategy" : "render.style";
        if (manifest.at("scope") != "runtime" || std::ranges::none_of(manifest.at("provides"), [&](const Json& item) {
                return item.at("contract") == contract && item.at("version") == 1;
            })) {
            throw ValidationError("E_SCHEMA", base + "/role", "Role must match a provided runtime contract");
        }
    }
    if (!metadata.contains("fields")) return;
    const auto& fields = metadata.at("fields");
    const auto& owner = manifest.at("id").get_ref<const std::string&>();
    bool selection = false;
    for (const auto& [key, field] : fields.items()) {
        const auto path = base + "/fields/" + key;
        const auto& type = field.at("type").get_ref<const std::string&>();
        const bool bounded = type == "integer" || type == "number";
        const auto fail = [&](const char* text) { throw ValidationError("E_SCHEMA", path, text); };
        if (!integral(field.at("order"))) fail("Invalid display order");
        if (bounded != field.contains("min") || bounded != field.contains("max") ||
            bounded != field.contains("step") || (type == "enum") != field.contains("options"))
            fail("Field type and constraints disagree");
        if (bounded) {
            const auto& min = field.at("min");
            const auto& max = field.at("max");
            const double step = field.at("step").get<double>();
            if (!number(min) || !number(max) || min.get<double>() >= max.get<double>() ||
                !std::isfinite(step) || step < 0.000001 || step > 1e8 ||
                (type == "integer" && (!integral(min) || !integral(max))) ||
                min.get<double>() < -1e12 || max.get<double>() > 1e12)
                fail("Invalid numeric range or drag step");
        }
        if (type == "enum") {
            std::set<std::string> unique;
            for (const auto& option : field.at("options"))
                if (!unique.insert(option.at("value").get<std::string>()).second) fail("Duplicate option");
        }
        if (!accepts_parameter(field, field.at("default"))) fail("Invalid default value");
        if (type == "module") {
            if (selection || field.at("default") != false) fail("Only one opt-in selector is allowed per module");
            if (field.contains("enabled_if") || metadata.contains("role"))
                fail("An opt-in selector cannot depend on its own inactive fields or replace a bound provider");
            selection = true;
        }
        if (field.contains("enabled_if")) {
            const auto trigger = field.at("enabled_if").get<std::string>();
            if (trigger == key || !fields.contains(trigger) || fields.at(trigger).at("type") != "boolean" ||
                fields.at(trigger).contains("enabled_if") || fields.at(trigger).contains("requires_any"))
                fail("Expected an independent boolean in the same module");
        }
        if ((field.contains("enabled_if") || field.contains("requires_any")) && !field.contains("disabled_reason"))
            fail("Conditional settings must explain disabled controls");
        for (const auto& contract : builtins) {
            if (contract.key == key && (owner != contract.owner || type != contract.type))
                fail("Reserved setting has the wrong module owner or type");
        }
    }
}

Json module_selection(const Catalog& catalog, const Json& project, const std::string& owner, bool enabled)
{
    auto candidate = project;
    auto& roots = candidate.at("modules");
    const auto it = std::ranges::find_if(roots, [&](const Json& root) { return root.at("id") == owner; });
    if (enabled) {
        if (it == roots.end())
            roots.push_back({{"id", owner}, {"version", catalog.packages.at(owner).manifest.at("version")}});
    } else {
        if (it == roots.end() || roots.size() == 1)
            throw ValidationError("E_MODULE_REFERENCED", owner, "This module is required by the project");
        roots.erase(it);
    }
    return candidate;
}

Json detail::parameter_values(const Catalog& catalog, const Json& project, const Json& activation_order)
{
    Json fields = Json::object();
    const auto& settings = project.at("settings");
    const Json empty = Json::object();
    const auto& saved = settings.contains("module_settings") ? settings.at("module_settings") : empty;
    if (!saved.is_object()) throw ValidationError("E_SETTINGS", "/settings/module_settings", "Expected a field map");
    const auto active_provider = [&](const std::string& id) {
        if (!contains_id(activation_order, id)) return false;
        const auto& manifest = catalog.packages.at(id).manifest;
        if (!manifest.contains("editor") || !manifest.at("editor").contains("role")) return true;
        const auto& slot = manifest.at("editor").at("role").get_ref<const std::string&>();
        return project.at("bindings").value(slot, "") == id;
    };
    std::set<std::string> known;
    for (const auto& [id, package] : catalog.packages) {
        const auto& manifest = package.manifest;
        const auto* declared = runtime_fields(manifest);
        if (!declared || !contains_id(manifest.at("platforms"), project.at("target"))) continue;
        const bool active = active_provider(id);
        for (const auto& [key, spec] : declared->items()) {
            const bool selection = spec.at("type") == "module";
            // A camera can be temporarily inactive. Keep its authored settings but
            // do not forward them to the Player or expose them as editable.
            if (!active && !selection && !saved.contains(key)) continue;
            Json value = spec.at("default");
            if (selection) value = active;
            else if (key == "movement_speed") value = settings.value("movement_speed", Json(1.0));
            else if (key == "damage") {
                const auto combat = settings.find("combat");
                if (combat == settings.end() || !combat->is_object())
                    throw ValidationError("E_SETTINGS", "/settings/combat", "Expected a combat object");
                if (combat->contains("rules") && !combat->at("rules").is_object())
                    throw ValidationError("E_SETTINGS", "/settings/combat/rules", "Expected a rules object");
                value = combat->value("rules", empty).value("damage", value);
            } else if (saved.contains(key)) {
                value = saved.at(key);
                if (!known.emplace(key).second)
                    throw ValidationError("E_SETTINGS", key, "More than one module owns this setting");
            }
            if (!accepts_parameter(spec, value))
                throw ValidationError("E_SETTINGS", "/settings/" + key, "Invalid value for " + id);
            if (!selection && !active) continue;
            if (fields.contains(key))
                throw ValidationError("E_SETTINGS", key, "More than one selected module owns this setting");
            auto& item = fields[key] = spec;
            item["owner"] = id;
            item["dependencies"] = manifest.at("dependencies");
            item["value"] = std::move(value);
            item["enabled"] = true;
            item["reason"] = "";
            if (!item.contains("unit")) item["unit"] = "";
        }
    }
    for (const auto& [key, value] : saved.items()) {
        if (!known.contains(key)) throw ValidationError("E_SETTINGS", "/settings/module_settings/" + key,
                                                       "Unknown or reserved module setting");
    }
    for (auto& field : fields) {
        if ((field.contains("enabled_if") && fields.at(field.at("enabled_if").get<std::string>()).at("value") != true) ||
            (field.contains("requires_any") && std::ranges::none_of(field.at("requires_any"),
                [&](const Json& provider){ return active_provider(provider.get_ref<const std::string&>()); }))) {
            field["enabled"] = false;
            field["reason"] = field.at("disabled_reason");
        }
    }
    return fields;
}

Json runtime_parameters(const Json& parameters)
{
    auto result = Json::object();
    for (const auto& [key, field] : parameters.items()) {
        if (field.at("enabled") == true && field.at("type") != "module" && !uses_legacy_storage(key))
            result[key] = field.at("value");
    }
    return result;
}
}
