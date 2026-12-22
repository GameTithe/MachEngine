#include "engine/commands/module_settings.hpp"

#include "engine/modules/player_profile.hpp"

#include <algorithm>

namespace maha::commands {
using modules::Json;
using modules::ValidationError;

namespace {
void apply(const modules::Catalog& catalog, Json& project, const std::string& key, const Json& value, const Json& field)
{
    const auto reject = [&](const std::string& message) {
        throw ValidationError("E_ARGUMENT", "/settings/" + key, message);
    };
    if (!field.at("enabled").get<bool>()) reject(field.at("reason").get<std::string>());
    if (!modules::accepts_parameter(field, value)) reject("Invalid value for " + field.at("label").get<std::string>());
    if (value == field.at("value")) return;
    auto& settings = project.at("settings");
    // Preserve the two established file paths. New fields have no access to
    // arbitrary project JSON pointers or bindings.
    if (key == "damage") {
        settings["combat"]["rules"]["damage"] = value;
    } else if (key == "movement_speed") {
        settings["movement_speed"] = value;
    } else if (field.at("type") == "module") {
        const auto& owner = field.at("owner").get_ref<const std::string&>();
        auto candidate = modules::module_selection(catalog, project, owner, value.get<bool>());
        const auto order = modules::activation_order(catalog, candidate);
        if ((std::find(order.begin(), order.end(), owner) != order.end()) != value.get<bool>())
            reject("Required by another module");
        project = std::move(candidate);
    } else if (value == field.at("default")) {
        if (settings.contains("module_settings")) {
            auto& values = settings.at("module_settings");
            values.erase(key);
            if (values.empty()) settings.erase("module_settings");
        }
    } else {
        settings["module_settings"][key] = value;
    }
}

}

Json set_module_settings(const modules::Catalog& catalog, Json& project, const Json& values, bool preview)
{
    if (!values.is_object()) throw ValidationError("E_ARGUMENT", "/settings", "Expected a field map");
    if (values.empty()) return Json::object();
    if (!modules::is_action_profile(project.at("preset").at("id").get_ref<const std::string&>()))
        throw ValidationError("E_ARGUMENT", "/settings", "Choose an action profile");

    // Resolve selectors, then switches, then dependent values regardless of JSON key order.
    auto candidate = project;
    auto remaining = values;
    auto accepted = Json::object();
    auto fields = modules::module_parameters(catalog, candidate, modules::activation_order(catalog, candidate));
    for (int phase = 0; phase < 3 && !remaining.empty(); ++phase) {
        bool changed = false;
        for (const auto& [key, value] : values.items()) {
            if (!remaining.contains(key) || !fields.contains(key)) continue;
            const auto& field = fields.at(key);
            const int priority = field.at("type") == "module" ? 0 : field.at("type") == "boolean" && !field.contains("enabled_if") ? 1 : 2;
            if (priority != phase) continue;
            if (preview && (field.at("enabled") == false || !modules::accepts_parameter(field, value))) continue;
            apply(catalog, candidate, key, value, field);
            accepted[key] = value;
            remaining.erase(key);
            changed = true;
        }
        if (changed && !remaining.empty())
            fields = modules::module_parameters(catalog, candidate, modules::activation_order(catalog, candidate));
    }
    if (!preview && !remaining.empty())
        throw ValidationError("E_ARGUMENT", "/settings/" + remaining.begin().key(), "Unknown or inactive module setting");
    project = std::move(candidate);
    return accepted;
}

void set_module_setting(const modules::Catalog& catalog, Json& project, std::string_view key, const Json& value)
{
    set_module_settings(catalog, project, {{std::string(key), value}});
}

}
