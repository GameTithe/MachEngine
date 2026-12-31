#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

namespace fs = std::filesystem;
using namespace maha::modules;

void check(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

void write_file(const fs::path& path, std::string_view bytes)
{
    std::ofstream output(path, std::ios::binary);
    output << bytes;
    output.close();
    check(static_cast<bool>(output), "Could not write test fixture");
}

std::string read_file(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    check(static_cast<bool>(input), "Could not read test fixture");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

Json reference(const std::string& id, const std::string& version = "0.1.0")
{
    return {{"id", id}, {"version", version}};
}

Json capability(const std::string& contract, std::uint64_t version = 1)
{
    return {{"contract", contract}, {"version", version}};
}

Json project(std::initializer_list<Json> selections, Json bindings = Json::object())
{
    Json modules = Json::array();
    for (const auto& selection : selections) {
        modules.push_back(selection);
    }
    return {{"schema_version", 1}, {"project_id", "resolver-test"}, {"name", "Resolver fixture"},
        {"target", "windows-x64"}, {"preset", reference("foundation.fixture")}, {"modules", std::move(modules)},
        {"bindings", std::move(bindings)}, {"settings", {{"simulation_hz", 60}}}};
}

class Fixture {
public:
    Fixture()
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        root = fs::temp_directory_path() / ("maha-resolver-tests-" + std::to_string(nonce));
        check(fs::create_directory(root), "Could not create independent resolver fixture directory");
    }

    ~Fixture()
    {
        std::error_code error;
        fs::remove_all(root, error);
    }

    void add(const std::string& id, const Json& overrides = Json::object())
    {
        Json manifest = {{"schema_version", 1}, {"id", id}, {"version", "0.1.0"}, {"kind", "native"},
            {"scope", "runtime"}, {"engine_api", 1}, {"platforms", {"windows-x64"}},
            {"provides", Json::array()}, {"requires", Json::array()}, {"dependencies", Json::array()},
            {"conflicts", Json::array()}, {"schemas", Json::object()}, {"tests", Json::array()},
            {"implementation_status", "implemented"},
            {"reload", {{"configuration", "session"}, {"implementation", "rebuild"}, {"state", "session"}}}};
        manifest.update(overrides);
        const auto package = root / id;
        fs::create_directory(package);
        write_file(package / "module.json", manifest.dump(2));
    }

    Catalog load() const
    {
        const auto result = load_catalog(root);
        if (!result.diagnostics.empty()) {
            const auto& first = result.diagnostics.front();
            throw std::runtime_error(first.location + ": " + first.message);
        }
        return result;
    }

    fs::path root;
};

template <class Run>
void expect_error(Run run, std::string_view code, std::string_view path)
{
    try {
        run();
    } catch (const ValidationError& error) {
        check(error.code == code, error.what());
        check(error.location.find(path) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("Expected failure " + std::string(code));
}

void test_streamed_archive_hash()
{
    Fixture fixture;
    const auto path = fixture.root / "export.zip";
    expect_error([&] { sha256_file(path); }, "E_PACKAGE_CONTENT", "export.zip");
    for (auto size : {0, 65536, 131089}) {
        std::string bytes(size, '\0');
        for (std::size_t i = 0; i < bytes.size(); ++i)
            bytes[i] = static_cast<char>((i * 73 + i / 65536) % 256);
        write_file(path, bytes);
        check(sha256_file(path) == sha256(bytes), "Archive digest changed across read boundaries");
    }
}

void test_closure_and_lock()
{
    Fixture fixture;
    fixture.add("maha.core", {{"provides", {capability("core.clock")}}});
    fixture.add("maha.world", {{"dependencies", {reference("maha.core")}}, {"provides", {capability("world.read")}}});
    fixture.add("maha.runtime", {{"dependencies", {reference("maha.world")}},
        {"requires", {capability("core.clock"), capability("platform.window"), capability("world.read")}}});
    fixture.add("maha.assets", {{"kind", "content"}});

    const auto request = project({reference("maha.runtime"), reference("maha.assets")});
    const auto catalog = fixture.load();
    const auto lock = resolve(catalog, request);
    check(lock.at("activation_order") == Json({"maha.assets", "maha.core", "maha.world", "maha.runtime"}), "Incorrect activation order");
    check(lock.at("status") == "not_built" && lock.at("modules").at(0).at("native_build_id").is_null(), "Resolver manufactured native build evidence");
    check(lock.at("modules").at(0).at("kind") == "content", "Module kind missing from lock");
    check(lock.at("modules").at(2).at("selection_reasons") == Json({"capability world.read for maha.runtime", "dependency of maha.runtime"}), "Missing selection reasons");
    validate_document(lock, DocumentKind::lock);

    const auto reverse_request = project({reference("maha.assets"), reference("maha.runtime")});
    check(resolve(catalog, reverse_request) == lock, "Selection array order changed deterministic lock");
    check(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "Incorrect SHA-256 result");

    const auto destination = fixture.root / "modules.lock.json";
    write_lock(destination, lock);
    check(read_document(destination, DocumentKind::lock) == lock, "Lock readback differs from resolved lock");
    const auto before = read_file(destination);
    expect_error([&] { write_lock(destination, resolve(catalog, project({reference("maha.missing")}))); },
        "E_MISSING_MODULE", "maha.missing");
    check(read_file(destination) == before, "Failed resolution overwrote existing lock");

    const auto assets = fixture.root / "maha.assets";
    write_file(assets / "payload.bin", std::string_view("a\0b", 3));
    const auto changed = resolve(catalog, request);
    check(changed.at("input_sha256") != lock.at("input_sha256"), "Package content was absent from input digest");
    check(changed.at("modules").at(0).at("content_sha256") != lock.at("modules").at(0).at("content_sha256"), "Package file was absent from content digest");
    write_lock(destination, changed);
    check(read_document(destination, DocumentKind::lock) == changed, "Atomic lock replacement was not readable");
}

void test_dependency_failures()
{
    Fixture fixture;
    fixture.add("maha.entry", {{"dependencies", {reference("maha.middle")}}});
    fixture.add("maha.middle", {{"dependencies", {reference("maha.absent")}}});
    fixture.add("maha.versioned", {{"dependencies", {reference("maha.middle", "2.0.0")}}});
    fixture.add("maha.cycle_a", {{"dependencies", {reference("maha.cycle_b")}}});
    fixture.add("maha.cycle_b", {{"dependencies", {reference("maha.cycle_a")}}});
    fixture.add("maha.planned", {{"implementation_status", "planned"}});
    fixture.add("maha.wrong_target", {{"platforms", {"linux-x64"}}});
    fixture.add("maha.wrong_api", {{"engine_api", 2}});
    fixture.add("maha.development", {{"scope", "development"}});
    fixture.add("maha.runtime", {{"dependencies", {reference("maha.development")}}});
    fixture.add("maha.left", {{"conflicts", {"maha.right"}}});
    fixture.add("maha.right");
    const auto catalog = fixture.load();

    const auto require_failure = [&](const std::string& id, std::string_view code, std::string_view path) {
        expect_error([&] { resolve(catalog, project({reference(id)})); }, code, path);
    };
    require_failure("maha.entry", "E_MISSING_MODULE", "maha.entry -> maha.middle -> maha.absent");
    require_failure("maha.versioned", "E_VERSION_CONFLICT", "maha.versioned -> maha.middle");
    require_failure("maha.cycle_a", "E_MODULE_CYCLE", "maha.cycle_a -> maha.cycle_b -> maha.cycle_a");
    require_failure("maha.planned", "E_MODULE_UNAVAILABLE", "maha.planned");
    require_failure("maha.wrong_target", "E_MODULE_COMPATIBILITY", "maha.wrong_target");
    require_failure("maha.wrong_api", "E_MODULE_COMPATIBILITY", "maha.wrong_api");
    require_failure("maha.runtime", "E_SCOPE_CONFLICT", "maha.runtime -> maha.development");
    expect_error([&] { resolve(catalog, project({reference("maha.left"), reference("maha.right")})); },
        "E_MODULE_CONFLICT", "maha.left -> maha.right");
}

void test_provider_selection()
{
    Fixture fixture;
    fixture.add("maha.camera_alternate", {{"provides", {capability("camera.strategy")}}});
    fixture.add("maha.camera_preferred", {{"provides", {capability("camera.strategy")}}});
    fixture.add("maha.camera_next", {{"provides", {capability("camera.strategy", 2)}}});
    fixture.add("maha.camera_consumer", {{"requires", {capability("camera.strategy")}}});
    fixture.add("maha.camera_major_limit", {{"requires", {capability("camera.strategy", 4294967297ULL)}}});
    fixture.add("maha.camera_debug", {{"scope", "development"}, {"provides", {capability("camera.strategy")}}});
    const auto catalog = fixture.load();

    auto input = project({reference("maha.camera_consumer"), reference("maha.camera_alternate"), reference("maha.camera_preferred")});
    expect_error([&] { resolve(catalog, input); }, "E_AMBIGUOUS_PROVIDER", "maha.camera_consumer -> camera.strategy@1");
    input["bindings"]["camera.primary"] = "maha.camera_preferred";
    const auto lock = resolve(catalog, input);
    const auto& order = lock.at("activation_order");
    check(std::ranges::find(order, "maha.camera_preferred") < std::ranges::find(order, "maha.camera_consumer"), "Chosen capability provider must start before consumer");
    check(lock.at("bindings").at("camera.primary").at("instance_scope") == "view", "Incorrect binding scope");

    input["bindings"]["camera.primary"] = "maha.camera_consumer";
    expect_error([&] { resolve(catalog, input); }, "E_BINDING", "/bindings/camera.primary");
    input["bindings"]["camera.primary"] = "maha.camera_next";
    expect_error([&] { resolve(catalog, input); }, "E_BINDING", "/bindings/camera.primary");
    input["bindings"] = Json::object();
    input["preset"]["id"] = "action.fixture";
    expect_error([&] { resolve(catalog, input); }, "E_BINDING", "/bindings/camera.primary");

    const auto missing = project({reference("maha.camera_consumer"), reference("maha.camera_next")});
    expect_error([&] { resolve(catalog, missing); }, "E_MISSING_CAPABILITY", "maha.camera_consumer -> camera.strategy@1");
    const auto wide_version = project({reference("maha.camera_major_limit"), reference("maha.camera_alternate")});
    expect_error([&] { resolve(catalog, wide_version); }, "E_MISSING_CAPABILITY", "maha.camera_major_limit -> camera.strategy@4294967297");
    const auto development = project({reference("maha.camera_consumer"), reference("maha.camera_debug")});
    expect_error([&] { resolve(catalog, development); }, "E_SCOPE_CONFLICT", "maha.camera_consumer -> camera.strategy@1");
}

} // namespace

int main()
{
    try {
        test_streamed_archive_hash();
        test_closure_and_lock();
        test_dependency_failures();
        test_provider_selection();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
