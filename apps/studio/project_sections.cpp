#include "project_sections.hpp"
#include "engine/commands/native_game.hpp"

#include <regex>

namespace maha::studio {
namespace {
using modules::Json;

[[noreturn]] void invalid(const std::string& id, const char* reason)
{
    throw modules::ValidationError("E_PROJECT_SECTION", "/settings/project_sections/" + id, reason);
}

void validate_notes(const Json& data)
{
    if (data.size() != 1 || !data.contains("text") || !data.at("text").is_string() ||
        data.at("text").get_ref<const std::string&>().size() > 4096)
        invalid("studio.notes", "Expected a text field of up to 4096 UTF-8 bytes");
}

Json upgrade_notes(unsigned version, const Json& data)
{
    if (version != 1 || data.size() != 1 || !data.contains("note"))
        invalid("studio.notes", "Expected a version 1 note");
    return {{"text", data.at("note")}};
}
}

void ProjectSections::add(std::string id, Codec codec)
{
    static const std::regex name(R"(^[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+$)");
    if (!std::regex_match(id, name) || !codec.version || !codec.validate ||
        !codecs_.emplace(id, std::move(codec)).second)
        invalid(id, "Invalid or duplicate section registration");
}

Json ProjectSections::load(const Json& settings) const
{
    auto sections = settings.value("project_sections", Json::object());
    if (!sections.is_object()) invalid("", "Expected a module map");
    for (auto& [id, section] : sections.items()) {
        if (!section.contains("version") || !section.at("version").is_number_integer() ||
            section.at("version") < 1 || !section.contains("data") || !section.at("data").is_object())
            invalid(id, "Invalid section envelope");
        const auto found = codecs_.find(id);
        if (found == codecs_.end()) continue;
        const auto& codec = found->second;
        const auto& version = section.at("version");
        auto& data = section.at("data");
        if (section.size() != 2 || version > codec.version)
            invalid(id, "Unsupported section format");
        if (version != codec.version) {
            if (!codec.upgrade) invalid(id, "Missing section migration");
            data = codec.upgrade(version.get<unsigned>(), data);
            if (!data.is_object()) invalid(id, "Migration must return an object");
            section["version"] = codec.version;
        }
        codec.validate(data);
    }
    return sections;
}

void ProjectSections::set(Json& settings, const std::string& id, const Json& data) const
{
    const auto found = codecs_.find(id);
    if (found == codecs_.end() || !data.is_object()) invalid(id, "Expected registered module and object");
    const auto& codec = found->second;
    codec.validate(data);
    auto sections = load(settings);
    sections[id] = {{"version", codec.version}, {"data", data}};
    settings["project_sections"] = std::move(sections);
}

const ProjectSections& project_sections()
{
    static const auto registry = [] {
        ProjectSections result;
        result.add("studio.notes", {2, validate_notes, upgrade_notes});
        result.add("studio.game", {1, commands::validate_game_data, {}});
        return result;
    }();
    return registry;
}

}
