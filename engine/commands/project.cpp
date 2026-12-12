#include "engine/commands/project.hpp"

#include "engine/commands/journal.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <fstream>
#include <string>
#include <system_error>
#include <utility>

namespace maha::commands {
namespace fs = std::filesystem;
namespace {

using modules::Json;
using modules::ValidationError;

constexpr auto project_file = "project.maha.json";

std::string utf8_path(const fs::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool empty_or_missing(const fs::path& directory)
{
    const auto status = fs::symlink_status(directory);
    if (!fs::exists(status)) {
        return false;
    }
    if (!fs::is_directory(status) || !fs::is_empty(directory)) {
        throw ValidationError("E_PROJECT_EXISTS", utf8_path(directory), "Project destination is occupied");
    }
    return true;
}

class StagedProject {
public:
    explicit StagedProject(const fs::path& parent)
        : path_(parent / (".maha-create-" + kernel::Uuid::generate().str()))
    {
        if (!fs::create_directory(path_)) {
            throw ValidationError("E_PROJECT_CREATE", utf8_path(path_), "Cannot reserve project staging directory");
        }
    }

    ~StagedProject()
    {
        std::error_code ignored;
        fs::remove(path_ / project_file, ignored);
        fs::remove(path_, ignored);
    }

    StagedProject(const StagedProject&) = delete;
    StagedProject& operator=(const StagedProject&) = delete;

    void write(const Json& manifest) const
    {
        std::ofstream stream(path_ / project_file, std::ios::binary | std::ios::out);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream << manifest.dump(2) << '\n';
        stream.close();
    }

    void publish(const fs::path& directory, bool existing_empty) const
    {
        if (existing_empty) {
            if (!empty_or_missing(directory)) {
                throw ValidationError("E_PROJECT_CREATE", utf8_path(directory), "Project directory disappeared");
            }
            modules::publish_path_no_replace(path_ / project_file, directory / project_file);
        } else {
            modules::publish_path_no_replace(path_, directory);
        }
    }

private:
    fs::path path_;
};

Json package_summary(const modules::Package& package)
{
    const auto& manifest = package.manifest;
    const auto status = manifest.value("implementation_status", std::string("planned"));
    const bool available = status == "implemented" || status == "validated";
    return {
        {"id", manifest.at("id")},
        {"version", manifest.at("version")},
        {"kind", manifest.at("kind")},
        {"scope", manifest.at("scope")},
        {"implementation_status", status},
        {"provides", available ? manifest.at("provides") : Json::array()},
        {"declared_provides", manifest.at("provides")},
    };
}

}

Json create_project(const fs::path& project_directory, const fs::path& preset_file, const modules::Catalog& catalog)
{
    if (project_directory.empty()) {
        throw ValidationError("E_PROJECT_CREATE", "project", "Project directory is required");
    }
    auto destination = fs::absolute(project_directory).lexically_normal();
    if (destination.has_relative_path() && destination.filename().empty()) {
        destination = destination.parent_path();
    }
    if (!destination.has_filename()) {
        throw ValidationError("E_PROJECT_CREATE", utf8_path(destination), "Project needs a directory name");
    }

    const bool existing_empty = empty_or_missing(destination);
    const auto preset = modules::read_document(preset_file, modules::DocumentKind::preset);
    Json manifest{
        {"schema_version", 1},
        {"project_id", kernel::Uuid::generate().str()},
        {"name", utf8_path(destination.filename())},
        {"target", preset.at("target")},
        {"preset", {{"id", preset.at("id")}, {"version", preset.at("version")}}},
        {"modules", preset.at("modules")},
        {"bindings", preset.at("bindings")},
        {"settings", preset.at("settings")},
    };
    modules::validate_document(manifest, modules::DocumentKind::project, utf8_path(destination / project_file));
    static_cast<void>(modules::resolve(catalog, manifest));

    fs::create_directories(destination.parent_path());
    const StagedProject staging{destination.parent_path()};
    staging.write(manifest);
    staging.publish(destination, existing_empty);
    return manifest;
}

Json list_modules(const modules::Catalog& catalog)
{
    auto packages = Json::array();
    auto diagnostics = Json::array();
    for (const auto& entry : catalog.packages) {
        packages.push_back(package_summary(entry.second));
    }
    for (const auto& diagnostic : catalog.diagnostics) {
        diagnostics.push_back({{"code", diagnostic.code}, {"path", diagnostic.location}, {"message", diagnostic.message}});
    }
    return {{"modules", std::move(packages)}, {"diagnostics", std::move(diagnostics)}};
}

Json inspect_module(const modules::Catalog& catalog, std::string_view id)
{
    auto found = catalog.packages.find(std::string(id));
    if (found == catalog.packages.end()) {
        throw ValidationError("E_MODULE_NOT_FOUND", std::string(id), "Module is not in the local catalog");
    }
    auto result = package_summary(found->second);
    result["manifest"] = found->second.manifest;
    return result;
}

Json validate_project(const fs::path& project_directory, const modules::Catalog& catalog, std::uint64_t* revision)
{
    return resolve_active_project(project_directory, catalog, false, revision);
}

Json resolve_project(const fs::path& project_directory, const modules::Catalog& catalog, std::uint64_t* revision)
{
    return resolve_active_project(project_directory, catalog, true, revision);
}

}
