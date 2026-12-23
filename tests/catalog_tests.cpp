#include "engine/modules/catalog.hpp"
#include "engine/modules/parameters.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using maha::modules::DocumentKind;
using maha::modules::Json;
using maha::modules::ValidationError;
using maha::modules::validate_document;
namespace fs = std::filesystem;

void require(bool condition, std::string_view reason)
{
    if (!condition) throw std::runtime_error(std::string(reason));
}

template<class Action>
void expect_error(Action action, std::string_view code, std::string_view location)
{
    try {
        action();
    } catch (const ValidationError& error) {
        require(error.code == code, error.what());
        require(error.location.ends_with(location), error.what());
        return;
    }
    throw std::runtime_error("expected a diagnostic at " + std::string(location));
}

Json module(std::string_view id)
{
    return Json{
        {"schema_version", 1}, {"id", id}, {"version", "1.0.0"}, {"kind", "native"},
        {"scope", "runtime"}, {"engine_api", 1}, {"platforms", {"windows-x64"}},
        {"provides", Json::array()}, {"requires", Json::array()}, {"dependencies", Json::array()},
        {"conflicts", Json::array()}, {"schemas", Json::object()},
        {"reload", {{"configuration", "session"}, {"implementation", "rebuild"}, {"state", "session"}}},
        {"tests", {"T-M1-03"}}
    };
}

Json project()
{
    return Json{
        {"schema_version", 1}, {"project_id", "catalog-tests"}, {"name", "Catalog tests"},
        {"target", "windows-x64"}, {"preset", {{"id", "test.foundation"}, {"version", "1.0.0"}}},
        {"modules", Json::array({{{"id", "test.valid"}, {"version", "1.0.0"}}})},
        {"bindings", Json::object()}, {"settings", Json::object()}
    };
}

Json field(std::string_view type, const Json& initial)
{
    return {{"type", type}, {"default", initial}, {"label", "Label"}, {"group", "Group"},
            {"description", "Help"}, {"order", 1}};
}

void check_field_metadata()
{
    auto bad = module("test.invalid");
    auto& fields = bad["editor"]["fields"] = Json::object();
    const auto reject = [&](std::string_view path) {
        expect_error([&] { validate_document(bad, DocumentKind::module); }, "E_SCHEMA", path);
        fields.clear();
    };
    fields["combat_enabled"] = field("boolean", true);
    reject("/fields/combat_enabled");
    fields["gate"] = field("boolean", true);
    fields["optional"] = field("module", false);
    fields["optional"]["enabled_if"] = "gate";
    fields["optional"]["disabled_reason"] = "Requires gate";
    reject("/fields/optional");
    fields["speed"] = field("number", 5.0);
    fields["speed"].update({{"min", 0}, {"max", 4}, {"step", 0.1}});
    reject("/fields/speed");
    fields["mode"] = field("enum", "true");
    fields["mode"]["options"] = Json::array({{{"label", "On"}, {"value", "true"}},
                                             {{"label", "Off"}, {"value", "false"}}});
    validate_document(bad, DocumentKind::module);
    require(maha::modules::accepts_parameter(fields.at("mode"), "false") &&
            !maha::modules::accepts_parameter(fields.at("mode"), false), "enum IDs must retain their string type");
    fields["mode"]["options"][1]["value"] = "true";
    reject("/fields/mode");
    bad["id"] = "maha.input";
    fields["movement_mode"] = field("boolean", true);
    reject("/fields/movement_mode");
    bad["editor"].update({{"name", "Camera"}, {"role", "camera.primary"}, {"order", 0}});
    reject("/editor/role");
}

void check_shapes()
{
    const auto valid = module("test.valid");
    validate_document(valid, DocumentKind::module);
    require(maha::modules::parse_document(valid.dump(), DocumentKind::module) == valid,
            "in-memory module document did not round-trip");
    const auto bytes_with_trailing_data = valid.dump() + std::string("\0more", 5);
    expect_error([&] { maha::modules::parse_document(bytes_with_trailing_data, DocumentKind::module, "input"); },
                 "E_JSON", "input#/");

    auto bad = valid;
    bad["schema_version"] = 2;
    expect_error([&] { validate_document(bad, DocumentKind::module); }, "E_SCHEMA_VERSION", "/schema_version");

    bad = valid;
    bad["version"] = "01.0.0";
    expect_error([&] { validate_document(bad, DocumentKind::module); }, "E_SCHEMA", "/version");

    bad = valid;
    bad["reload"]["state"] = "immediate";
    expect_error([&] { validate_document(bad, DocumentKind::module); }, "E_SCHEMA", "/reload/state");

    bad = valid;
    bad.erase("provides");
    expect_error([&] { validate_document(bad, DocumentKind::module); }, "E_SCHEMA", "/provides");

    auto profile = project();
    validate_document(profile, DocumentKind::project);
    profile["modules"].push_back({{"id", "test.valid"}, {"version", "2.0.0"}});
    expect_error([&] { validate_document(profile, DocumentKind::project); }, "E_DUPLICATE_ID", "/modules/1/id");

    auto preset = project();
    preset["id"] = "test.foundation";
    preset["version"] = "1.0.0";
    preset.erase("project_id");
    preset.erase("name");
    preset.erase("preset");
    preset["acceptance_suite"] = {"T-M1-03"};
    preset["verification"] = {{"status", "planned"}, {"engine_build_id", nullptr},
                              {"graph_sha256", nullptr}, {"evidence", Json::array()}};
    validate_document(preset, DocumentKind::preset);
    preset["verification"]["status"] = "verified";
    expect_error([&] { validate_document(preset, DocumentKind::preset); }, "E_SCHEMA", "/verification/engine_build_id");
}

void check_runtime_shapes()
{
    const std::string digest(64, 'a');
    Json lock{
        {"schema_version", 1}, {"status", "not_built"}, {"engine_api", 1}, {"engine_build_id", nullptr},
        {"toolchain_lock_hash", nullptr}, {"luau_revision", nullptr}, {"project_profile", "test.foundation"},
        {"target", "windows-x64"}, {"input_sha256", digest}, {"activation_order", {"test.valid"}},
        {"modules", Json::array({{{"id", "test.valid"}, {"version", "1.0.0"}, {"kind", "native"},
                                 {"content_sha256", digest}, {"native_build_id", nullptr},
                                 {"selection_reasons", {"project root"}}}})},
        {"bindings", Json::object()}
    };
    validate_document(lock, DocumentKind::lock);
    lock["activation_order"][0] = "test.unknown";
    expect_error([&] { validate_document(lock, DocumentKind::lock); }, "E_LOCK_ORDER", "/activation_order/0");

    Json plan{
        {"schema_version", 1}, {"status", "ready"}, {"plan_id", "test-plan"}, {"plan_sha256", digest},
        {"base_revision", 0},
        {"base_profile", "test.foundation"}, {"target_profile", "test.foundation"},
        {"base_profile_sha256", digest}, {"candidate_profile_sha256", digest}, {"candidate_lock_sha256", digest},
        {"candidate", project()}, {"binding_changes", Json::array()}, {"required_actions", {"validate"}},
        {"added_modules", Json::array()}, {"removed_modules", Json::array()},
        {"minimum_reload_class_at_phase2", "session"}
    };
    validate_document(plan, DocumentKind::plan);
    plan["candidate"]["modules"][0]["version"] = "broken";
    expect_error([&] { validate_document(plan, DocumentKind::plan); }, "E_SCHEMA", "/candidate/modules/0/version");
}

class TestDirectory {
public:
    TestDirectory()
    {
        const auto unique_name = "maha-catalog-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        path = fs::temp_directory_path() / unique_name;
        require(fs::create_directory(path), "unable to create catalog test directory");
    }

    ~TestDirectory()
    {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path path;
};

void write_text(const fs::path& path, std::string_view content)
{
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream << content;
    stream.close();
    require(static_cast<bool>(stream), "could not write catalog fixture");
}

void check_quarantine()
{
    const TestDirectory directory;
    write_text(directory.path / "a" / "module.json", module("test.duplicate").dump());
    write_text(directory.path / "b" / "module.json", module("test.duplicate").dump());
    write_text(directory.path / "c" / "module.json", module("test.planned").dump());

    auto implemented = module("test.valid");
    implemented["implementation_status"] = "implemented";
    write_text(directory.path / "d" / "module.json", implemented.dump());

    const auto nested_duplicate = directory.path / "e" / "module.json";
    constexpr std::string_view malformed = R"({"layers":[0,{"status":1,"sta\u0074us":2}]})";
    write_text(nested_duplicate, malformed);
    expect_error([&] { maha::modules::read_document(nested_duplicate, DocumentKind::module); },
                 "E_DUPLICATE_KEY", "/layers/1/status");

    const auto catalog = maha::modules::load_catalog(directory.path);
    require(catalog.packages.size() == 2, "a malformed or duplicate package survived quarantine");
    require(catalog.packages.at("test.planned").manifest.at("implementation_status") == "planned",
            "missing status did not default to planned");
    require(catalog.packages.at("test.valid").manifest.at("implementation_status") == "implemented",
            "explicit implementation status was changed");
    require(catalog.diagnostics.size() == 3, "each quarantined package should be reported");
    require(fs::file_size(nested_duplicate) == malformed.size(), "bad package was modified");
    require(std::count_if(catalog.diagnostics.begin(), catalog.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.code == "E_DUPLICATE_ID" && diagnostic.location.ends_with("module.json#/id");
    }) == 2, "both conflicting manifests need precise diagnostics");
}

void check_field_ownership()
{
    const TestDirectory directory;
    for (const auto* id : {"test.first", "test.second", "test.planned"}) {
        auto manifest = module(id);
        if (manifest.at("id") != "test.planned") manifest["implementation_status"] = "implemented";
        manifest["editor"]["fields"]["extra_flag"] = field("boolean", false);
        write_text(directory.path / id / "module.json", manifest.dump());
    }
    const auto catalog = maha::modules::load_catalog(directory.path);
    require(catalog.packages.size() == 1 && catalog.packages.contains("test.planned"),
            "a conflicting runtime key survived, or a planned package was treated as active");
    require(catalog.diagnostics.size() == 2 && std::ranges::all_of(catalog.diagnostics, [](const auto& issue) {
        return issue.code == "E_DUPLICATE_ID" && issue.location.ends_with("module.json#/editor/fields/extra_flag");
    }), "each conflicting field must identify its manifest");
}

#ifdef MAHA_TEST_MODULE_RESOLVER
void check_parameter_graph()
{
    using namespace maha::modules;
    Catalog catalog;
    const auto add = [&](const std::string& id) -> Json& {
        auto& manifest = catalog.packages[id].manifest = module(id);
        manifest["implementation_status"] = "implemented";
        return manifest;
    };
    auto& base = add("test.valid");
    auto& item = add("test.optional");
    item["editor"]["fields"]["extra_enabled"] = field("module", false);
    const auto profile = project();
    const auto selector = [&](const Json& candidate) {
        return module_parameters(catalog, candidate, activation_order(catalog, candidate)).at("extra_enabled");
    };
    item["dependencies"].push_back({{"id", "test.missing"}, {"version", "1.0.0"}});
    const auto blocked = selector(profile);
    require(blocked.at("enabled") == false && blocked.at("reason").get<std::string>().contains("test.missing"),
            "an unavailable optional module needs the missing dependency reason");
    add("test.missing");
    require(selector(profile).at("enabled") == true, "valid optional dependency closure rejected");
    const auto opted_in = module_selection(catalog, profile, "test.optional", true);
    require(selector(opted_in).at("value") == true && selector(opted_in).at("enabled") == true,
            "optional selection could not be switched back off");
    base["dependencies"].push_back({{"id", "test.optional"}, {"version", "1.0.0"}});
    require(selector(opted_in).at("enabled") == false, "transitively required module could be turned off");
    base["dependencies"].clear();
    base["conflicts"].push_back("test.optional");
    require(selector(profile).at("enabled") == false, "an existing package's conflict was not checked");
}

void check_bound_fields()
{
    using namespace maha::modules;
    Catalog catalog;
    auto& camera = catalog.packages["maha.camera.third_person"].manifest = module("maha.camera.third_person");
    camera["implementation_status"] = "implemented";
    camera["provides"].push_back({{"contract", "camera.strategy"}, {"version", 1}});
    camera["editor"] = {{"name", "Third"}, {"role", "camera.primary"}, {"order", 1}};
    auto& distance = camera["editor"]["fields"]["camera_distance"] = field("number", 4);
    distance.update({{"min", 1}, {"max", 12}, {"step", 0.05}});
    validate_document(camera, DocumentKind::module);
    auto& input = catalog.packages["maha.input"].manifest = module("maha.input");
    input["implementation_status"] = "implemented";
    auto& rotation = input["editor"]["fields"]["rotation_speed"] = field("number", 1);
    rotation.update({{"min", 0.1}, {"max", 5}, {"step", 0.01}, {"requires_any", {"maha.camera.third_person"}},
                     {"disabled_reason", "Use a compatible camera"}});
    validate_document(input, DocumentKind::module);
    auto profile = project();
    profile["settings"]["module_settings"]["camera_distance"] = 6.25;
    profile["bindings"]["camera.primary"] = "maha.camera.top_down";
    Json order = {"maha.camera.third_person", "maha.input"};
    const auto fields = [&] { return module_parameters(catalog, profile, order); };
    const auto inactive = fields();
    require(!inactive.contains("camera_distance") && inactive.at("rotation_speed").at("enabled") == false &&
            runtime_parameters(inactive).empty(), "an unbound camera contributed runtime values");
    profile["bindings"]["camera.primary"] = "maha.camera.third_person";
    const auto active = runtime_parameters(fields());
    require(active.at("camera_distance") == 6.25 && active.at("rotation_speed") == 1,
            "rebinding did not recover an inactive override and the default");

    auto& melee = catalog.packages["maha.combat.melee"].manifest = module("maha.combat.melee");
    melee["implementation_status"] = "implemented";
    auto& damage = melee["editor"]["fields"]["damage"] = field("integer", 10);
    damage.update({{"min", 1}, {"max", 10000}, {"step", 1}});
    order.push_back("maha.combat.melee");
    expect_error(fields, "E_SETTINGS", "/settings/combat");
    profile["settings"]["combat"]["rules"] = Json::array();
    expect_error(fields, "E_SETTINGS", "/settings/combat/rules");
}
#endif

}

int main()
{
    try {
        check_shapes();
        check_field_metadata();
        check_runtime_shapes();
        check_quarantine();
        check_field_ownership();
#ifdef MAHA_TEST_MODULE_RESOLVER
        check_parameter_graph();
        check_bound_fields();
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
