#include "engine/modules/catalog.hpp"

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

}

int main()
{
    try {
        check_shapes();
        check_runtime_shapes();
        check_quarantine();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
