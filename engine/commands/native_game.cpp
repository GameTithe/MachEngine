#include "engine/commands/native_game.hpp"
#include "engine/commands/game_tools.hpp"
#include "engine/commands/authoring.hpp"
#include "engine/assets/ready.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"
#if __has_include("game_version.generated.hpp")
#include "game_version.generated.hpp"
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>

namespace maha::commands {
namespace {
namespace fs = std::filesystem;
using modules::ValidationError;
using modules::sha256;
using assets::path_text;
constexpr auto section = "studio.game";
const fs::path cmake = fs::u8path(MAHA_CMAKE_COMMAND);
const fs::path engine = fs::u8path(MAHA_SOURCE_ROOT);

[[noreturn]] void invalid(std::string_view problem, std::string_view field = "")
{
    throw ValidationError("E_GAME_DATA", "/settings/project_sections/studio.game/data/" + std::string(field),
                          std::string(problem));
}

bool word(std::string_view key, bool dotted = false)
{
    const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
    return !key.empty() && key.size() <= 64 && letter(key.front()) &&
        std::ranges::all_of(key, [&](char c) {
            return letter(c) || (c >= '0' && c <= '9') || c == '_' || (dotted && c == '.');
        });
}

void label(const Json& v)
{
    if (!v.is_string()) invalid("Expected a text label");
    const auto& text = v.get_ref<const std::string&>();
    if (text.empty() || text.size() > 128 || text.find("##") != text.npos ||
        std::ranges::any_of(text, [](unsigned char c) { return c < 32; })) invalid("Invalid display label");
}

void check_value(const Json& field, const Json& value)
{
    const auto key = field.at("key").get<std::string>();
    const auto type = field.at("type").get<std::string>();
    if (type == "boolean") {
        if (value.is_boolean()) return;
    } else if (type == "luau") {
        if (value.is_string()) {
            const auto& source = value.get_ref<const std::string&>();
            if (!source.empty() && source.size() <= 8192 && source.find('\0') == source.npos) return;
        }
    } else if (type == "choice") {
        const auto& options = field.at("options");
        if (!options.is_array() || options.empty() || options.size() > 128) invalid("Invalid choices", key);
        for (const auto& option : options) label(option);
        if (value.is_number_integer() && value >= 0 && value < options.size()) return;
    } else if (type == "color") {
        if (value.is_number_integer() && value >= 0 && value <= 0xffffff) return;
    } else if (type == "number" || type == "integer") {
        const auto numeric = [&](const Json& number) {
            return (type == "integer" ? number.is_number_integer() : number.is_number()) &&
                std::isfinite(number.get<double>()) && std::abs(number.get<double>()) <= 1e9;
        };
        const auto& lo = field.at("min");
        const auto& hi = field.at("max");
        if (numeric(lo) && numeric(hi) && lo < hi && numeric(value) && value >= lo && value <= hi) return;
    }
    invalid("Invalid game setting or out of range value", key);
}

bool uuid(const Json& value)
{
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    const auto id = kernel::Uuid::parse(text);
    return id && id->str() == text;
}
}

const Json* native_game(const Json& project)
{
    if (!project.contains("settings")) return nullptr;
    const auto& settings = project.at("settings");
    if (!settings.contains("project_sections")) return nullptr;
    const auto& sections = settings.at("project_sections");
    if (!sections.contains(section)) return nullptr;
    const auto& entry = sections.at(section);
    if (!entry.is_object() || entry.size() != 2 || !entry.contains("version") ||
        !entry.at("version").is_number_integer() || entry.at("version") != 1 ||
        !entry.contains("data") || !entry.at("data").is_object()) invalid("Unsupported game section");
    return &entry.at("data");
}

void validate_game_data(const Json& data)
{
    try {
        const auto& fields = data.at("fields");
        const auto& values = data.at("values");
        const auto& roles = data.at("roles");
        const bool has_orientation = data.contains("positive_x_right");
        if (data.size() != 4 + has_orientation || (has_orientation && !data.at("positive_x_right").is_boolean()) ||
            !word(data.at("target").get<std::string>()) ||
            !fields.is_array() || fields.size() > 128 || !values.is_object() || fields.size() != values.size() ||
            !roles.is_object() || roles.size() > 1024) invalid("Invalid native game schema");
        std::set<std::string> keys;
        for (const auto& field : fields) {
            const auto key = field.at("key").get<std::string>();
            if (!word(key) || !keys.insert(key).second) invalid("Invalid or duplicate field", key);
            label(field.at("label"));
            label(field.at("group"));
            check_value(field, field.at("default"));
            check_value(field, values.at(key));
        }
        std::set<std::string> entities;
        for (const auto& [role, binding] : roles.items()) {
            if (!word(role, true) || !binding.is_object() || binding.size() != 3 + binding.contains("ground") ||
                !uuid(binding.at("entity")) || !entities.insert(binding.at("entity").get<std::string>()).second ||
                !binding.at("required").is_boolean() || !assets::digest_text(binding.at("original_key").get<std::string>()))
                invalid("Invalid game role", role);
            if (binding.contains("ground")) {
                const auto& ground = binding.at("ground");
                const auto& low = ground.at("min_scale");
                const auto& high = ground.at("max_scale");
                if (ground.size() != 2 || !low.is_number() || !high.is_number() ||
                    !(low >= 0.001 && low < high && high <= 100000))
                    invalid("Invalid ground scale limits", role);
            }
        }
    } catch (const Json::exception&) { invalid("Missing or invalid game property"); }
}

void validate_game_roles(const Json& data, const Json& scene)
{
    for (const auto& [role, binding] : data.at("roles").items()) {
        if (binding.at("required") == true && std::ranges::none_of(scene.at("entities"), [&](const Json& entity) {
                return entity.at("id") == binding.at("entity") && entity.at("components").contains("mesh_renderer");
            })) invalid("Required game object is missing", role);
    }
}

void edit_game_value(Json& project, const std::string& key, const Json& value)
{
    const auto* data = native_game(project);
    if (!data || !data->at("values").contains(key)) invalid("Unknown game setting", key);
    const auto& fields = data->at("fields");
    const auto field = std::ranges::find_if(fields, [&](const Json& item) { return item.at("key") == key; });
    if (field == fields.end()) invalid("Unknown game setting", key);
    check_value(*field, value);
    project["settings"]["project_sections"][section]["data"]["values"][key] = value;
}

namespace {
void authorize(NativeAccess access)
{
    if (!access.trusted)
        throw ValidationError("E_GAME_TRUST", "", "프로젝트 설정에서 이 프로젝트의 C++ 빌드와 실행을 먼저 허용하세요.");
}

fs::path subdir(const fs::path& parent, const fs::path& name)
{
    const auto child = parent / name;
    fs::create_directory(child);
    if (!assets::ordinary_path(child, true))
        throw ValidationError("E_GAME_PATH", path_text(child), "Expected a local directory, not a link");
    return child;
}

std::string digest(const fs::path& file)
{
    if (!assets::ordinary_path(file, false))
        throw ValidationError("E_GAME_FILE", path_text(file), "Missing or linked game file");
    return sha256(assets::read_file(file, 256ull * 1024 * 1024));
}

std::string code_key(const fs::path& root)
{
    // Only executable inputs belong in this fingerprint. Scene edits reuse the compiled Player.
    Json files = Json::object();
    for (const auto* file : {"CMakeLists.txt", "engine.maha.json", "CMakePresets.json"})
        if (fs::exists(root / file)) files[file] = digest(root / file);
    for (const auto* dir : {"src", "Audio", "cmake", "include"}) {
        if (!fs::exists(root / dir)) continue;
        if (!assets::ordinary_path(root / dir, true)) invalid("Invalid source directory", dir);
        for (const auto& item : fs::recursive_directory_iterator(root / dir)) {
            if (item.is_directory() && assets::ordinary_path(item.path(), true)) continue;
            if (files.size() >= 4096) invalid("Too many native sources", dir);
            files[path_text(item.path().lexically_relative(root))] = digest(item.path());
        }
    }
    // The CLI and Studio built from one SDK share the same immutable game binaries.
#if defined(MAHA_GAME_SOURCE_HASH)
    files["host"] = MAHA_GAME_SOURCE_HASH;
#else
    static const auto editor = [] {
        wchar_t path[32768]{};
        const auto n = GetModuleFileNameW(nullptr, path, 32768);
        if (!n || n >= 32768) invalid("Cannot identify current editor");
        return digest(fs::path(path));
    }();
    files["host"] = editor;
#endif
    files["sdk"] = path_text(engine);
    return sha256(files.dump());
}

struct Content {
    Json document;
    std::set<std::string> assets;
    std::string bytes;
    std::string hash;
};

Content make_content(const fs::path& root, const Json& project, std::uint64_t revision, bool shipping)
{
    const auto* game = native_game(project);
    if (!game) invalid("No native game configured");
    validate_game_data(*game);
    auto scene = Json::parse(assets::read_file(action_scene(root, project), 32ull << 20));
    validate_game_roles(*game, scene);
    Content result;
    Json keys = Json::object();
    for (const auto& entity : scene.at("entities")) {
        const auto& parts = entity.at("components");
        if (!parts.contains("mesh_renderer")) continue;
        const auto id = parts.at("mesh_renderer").at("asset_id").get<std::string>();
        if (id.starts_with("builtin.") || !result.assets.insert(id).second) continue;
        if (!uuid(id)) invalid("Invalid asset ID");
        const auto file = root / ".maha/assets/records" / (id + ".json");
        const auto record = Json::parse(assets::read_file(file, assets::max_ready_bytes));
        if (record.at("asset_id") != id || !assets::digest_text(record.at("key").get<std::string>()))
            invalid("Corrupted asset reference", id);
        keys[id] = record.at("key");
    }
    result.document = {{"schema_version", 1}, {"mode", shipping ? "package" : "studio"},
                       {"revision", revision}, {"project_id", project.at("project_id")},
                       {"name", project.at("name")}, {"bindings", project.at("bindings")},
                       {"scene", std::move(scene)}, {"game", *game}, {"assets", std::move(keys)},
                       {"toon", project.at("settings").value("toon", Json::object())}};
    result.bytes = result.document.dump();
    result.hash = sha256(result.bytes);
    return result;
}

fs::path runtime_dir(const fs::path& root)
{
    return subdir(subdir(root, ".maha"), "runtime");
}

fs::path output_file(const fs::path& root, std::string_view target)
{
    return root / "out/mach-build/Release" / fs::u8path(std::string(target) + ".exe");
}

struct Binary {
    fs::path path;
    std::string hash;
    std::string sources;
};

Binary compile_game(const fs::path& root, const fs::path& logs, const Json& game, bool shipping,
                    const BuildProgress& progress)
{
    const auto target = game.at("target").get<std::string>() + (shipping ? "" : "PIE");
    const auto build = subdir(subdir(root, "out"), "mach-build");
    const auto exe = output_file(root, target);
    const auto stamp = runtime_dir(root) / (target + ".build.json");
    const auto sources = code_key(root);
    if (assets::ordinary_path(stamp, false) && assets::ordinary_path(exe, false)) {
        const auto prior = Json::parse(assets::read_file(stamp, 4096), nullptr, false);
        if (prior.is_object() && prior.value("sources", "") == sources) {
            const auto hash = digest(exe);
            if (prior.value("hash", "") == hash) return {exe, hash, sources};
        }
    }
    if (progress) progress(BuildStep::configure);
    game_tools::invoke(cmake, {L"-S", root.native(), L"-B", build.native(), L"-A", L"x64",
                    L"-DMAHA_ENGINE_ROOT:PATH=" + engine.native()}, root, logs / "configure.log", 600'000);
    if (progress) progress(BuildStep::compile);
    game_tools::invoke(cmake, {L"--build", build.native(), L"--config", L"Release", L"--parallel", L"4",
                       L"--target", fs::u8path(target).native()}, root, logs / "build.log", 2'400'000);
    if (sources != code_key(root))
        throw ValidationError("E_BUILD_STALE", "", "Game sources changed during compilation");
    const auto hash = digest(exe);
    modules::replace_file_atomically(stamp, Json{{"hash", hash}, {"sources", sources}}.dump());
    return {exe, hash, sources};
}

Json smoke(const fs::path& exe, const fs::path& manifest, const Content& content, const fs::path& log,
           NativeAccess access)
{
    const auto report = log / "report.json", capture = log / "preview.bmp";
    std::vector<std::wstring> args{L"--hidden", L"--frames", L"2", L"--mach-content", manifest.native(),
        L"--mach-report", report.native(), L"--log", (log / "validation.log").native(), L"--capture", capture.native()};
    if (access.software_dx12) args.emplace_back(L"--warp");
    if (access.gpu_debug) args.emplace_back(L"--debug-dx12");
    try {
        game_tools::invoke(exe, args, exe.parent_path(), log / "run.log", 120'000);
    } catch (const ValidationError&) {
        if (assets::ordinary_path(log / "validation.log", false)) {
            const auto reason = assets::read_file(log / "validation.log", 8192);
            if (!reason.empty()) throw ValidationError("E_GAME_SMOKE", "", reason.substr(0, 512));
        }
        throw;
    }
    const auto result = Json::parse(assets::read_file(report, 65536));
    if (!result.is_object() || content.document.at("project_id") != result.value("project_id", "") ||
        result.at("revision") != content.document.at("revision") || result.value("content_sha256","") != content.hash ||
        result.at("submitted_frames") != 2 || result.at("software_adapter") != access.software_dx12 ||
        result.value("adapter", "").empty() || result.at("errors") != 0 ||
        !assets::ordinary_path(capture, false) || fs::file_size(capture) <= 54 ||
        digest(manifest) != content.hash)
        throw ValidationError("E_GAME_SMOKE", path_text(log), "Player did not render this project revision");
    return result;
}

void verify_build(const fs::path& root, const ProjectSnapshot& active, const Json& lock, const Json& receipt,
                  const Content& content)
{
    const auto target = content.document.at("game").at("target").get<std::string>() + "PIE";
    if (receipt.value("native_game", 0) != 1 || receipt.at("revision") != active.revision ||
        receipt.at("lock_sha256") != sha256(lock.dump()) || !uuid(receipt.at("build_id")) ||
        receipt.at("content_sha256") != content.hash || receipt.at("sources") != code_key(root) ||
        receipt.at("artifact_sha256") != digest(output_file(root, target)) ||
        receipt.at("engine_build_id") != receipt.at("artifact_sha256") ||
        digest(root / ".maha/runtime" / (content.hash + ".json")) != content.hash)
        throw ValidationError("E_BUILD_STALE", "", "The game needs a new build");
}

struct Stage {
    fs::path path;
    explicit Stage(const fs::path& parent) : path(parent / (".staging-" + kernel::Uuid::generate().str()))
    {
        if (!fs::create_directory(path)) throw ValidationError("E_PACKAGE", path_text(path), "Cannot stage game");
    }
    ~Stage()
    {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
};
}

PreparedChange prepare_game(const fs::path& root, const Json& candidate, const Json& lock,
                            std::uint64_t revision, NativeAccess access, const BuildProgress& progress)
{
    authorize(access);
    validate_action_candidate(root, candidate);
    const auto content = make_content(root, candidate, revision, false);
    const auto id = kernel::Uuid::generate().str();
    const auto runtime = runtime_dir(root);
    const auto logs = subdir(runtime, id);
    const auto manifest = runtime / (content.hash + ".json");
    const auto player = compile_game(root, logs, content.document.at("game"), false, progress);
    if (progress) progress(BuildStep::verify);
    modules::replace_file_atomically(manifest, content.bytes);
    const auto result = smoke(player.path, manifest, content, logs, access);
    Json build{{"native_game", 1}, {"revision", revision}, {"build_id", id}, {"configuration", "development"},
        {"cmake_config", "Release"}, {"studio_ready", true}, {"lock_sha256", sha256(lock.dump())},
        {"engine_build_id", player.hash}, {"artifact_sha256", player.hash}, {"sources", player.sources},
        {"content_sha256", content.hash}, {"report_sha256", digest(logs / "report.json")}};
    verify_build(root, {candidate, revision}, lock, build, make_content(root, candidate, revision, false));
    return {build, result};
}

BuildInspection inspect_game(const fs::path& root, const ProjectSnapshot& active, const Json& lock)
{
    BuildInspection out;
    const auto file = root / ".maha/build.json";
    if (!assets::ordinary_path(file, false)) return out;
    const auto receipt = Json::parse(assets::read_file(file, 65536));
    const auto content = make_content(root, active.document, active.revision, false);
    verify_build(root, active, lock, receipt, content);
    out.build = receipt;
    const auto report = root / ".maha/runtime" / receipt.at("build_id").get<std::string>() / "report.json";
    if (!assets::ordinary_path(report, false) || receipt.at("report_sha256") != digest(report)) return out;
    const auto record = Json::parse(assets::read_file(report, 65536));
    if (record.value("software_adapter", true) || record.at("errors") != 0 ||
        record.value("submitted_frames", 0) != 2 || record.value("adapter", "").empty() ||
        record.at("revision") != active.revision ||
        record.at("project_id") != active.document.at("project_id") || record.at("content_sha256") != content.hash)
        return out;
    // Each native build receipt has its own smoke run, even when the binary is reused.
    out.verification = {{"verified", true}, {"target", "windows-x64"}, {"revision", active.revision},
        {"project_id", active.document.at("project_id")}, {"profile", active.document.at("preset").at("id")},
        {"build_id", receipt.at("build_id")}, {"engine_build_id", receipt.at("engine_build_id")},
        {"run_id", receipt.at("build_id")}, {"lock_sha256", receipt.at("lock_sha256")},
        {"software_adapter", false}, {"errors", 0},
        {"adapter", record.at("adapter")}, {"submitted_frames", record.at("submitted_frames")}};
    return out;
}

Json play_game(const fs::path& root, const ProjectSnapshot& active, const Json& lock,
               const Json& receipt, const StudioRun& studio, NativeAccess access)
{
    authorize(access);
    if (!studio.channel || studio.revision != active.revision)
        throw ValidationError("E_PLAY_MODE", "", "Expected current Studio session");
    const auto content = make_content(root, active.document, active.revision, false);
    verify_build(root, active, lock, receipt, content);
    const auto game = content.document.at("game").at("target").get<std::string>();
    const auto exe = output_file(root, game + "PIE");
    const auto runtime = runtime_dir(root);
    const auto log = runtime / ("run-" + kernel::Uuid::generate().str() + ".log");
    std::vector<std::wstring> args{L"--mach-content", (runtime / (content.hash + ".json")).native()};
    if (access.hidden) args.emplace_back(L"--hidden");
    if (access.software_dx12) args.emplace_back(L"--warp");
    if (access.gpu_debug) args.emplace_back(L"--debug-dx12");
    args.emplace_back(L"--mach-studio");
    game_tools::invoke(exe, args, exe.parent_path(), log, INFINITE, &studio);
    return {{"run_log", path_text(log)}, {"render_style", active.document.at("bindings").at("render.style")}};
}

Json export_game(const fs::path& root, const modules::Catalog& catalog, const ProjectSnapshot& active,
                 NativeAccess access, const BuildProgress& progress)
{
    authorize(access);
    validate_action_candidate(root, active.document);
    const auto content = make_content(root, active.document, active.revision, true);
    const auto& game = content.document.at("game");
    const auto title = game.at("target").get<std::string>();
    const auto base = subdir(subdir(root, "Exports"), "Windows");
    const auto id = kernel::Uuid::generate().str();
    const auto folder = base / (title + "-r" + std::to_string(active.revision) + "-" + id.substr(0, 8));
    const auto logs = subdir(runtime_dir(root), id);
    const auto binary = compile_game(root, logs, game, true, progress);
    if (progress) progress(BuildStep::verify);
    Stage stage(base);
    const auto package = subdir(stage.path, title);
    const auto exe = package / (title + ".exe");
    fs::copy_file(binary.path, exe);
    for (const auto& file : fs::directory_iterator(binary.path.parent_path())) {
        const auto name = file.path().filename();
        if (name.native().starts_with(L"LICENSE-") && name.extension() == L".txt" &&
            assets::ordinary_path(file.path(), false)) fs::copy_file(file.path(), package / name);
    }
    if (assets::ordinary_path(root / "PLAY.md", false)) fs::copy_file(root / "PLAY.md", package / "PLAY.md");
    game_tools::stage_assets(root, package, content.assets);
    const auto manifest = package / "game.maha.json";
    modules::create_file_atomically(manifest, content.bytes);
    auto result = smoke(exe, manifest, content, logs, access);
    if (digest(exe) != binary.hash || binary.sources != code_key(root))
        throw ValidationError("E_BUILD_STALE", path_text(root), "Native Player changed during export");
    const auto archive = title + ".zip";
    game_tools::invoke(cmake, {L"-E", L"tar", L"cf", fs::u8path(archive).native(), L"--format=zip",
                       fs::u8path(title).native()}, stage.path, logs / "archive.log", 180'000);
    result["executable"] = path_text(folder / title / exe.filename());
    result["archive"] = path_text(folder / archive);
    result["artifact_sha256"] = binary.hash;
    result["archive_sha256"] = modules::sha256_file(stage.path / archive);
    result["asset_count"] = content.assets.size();
    modules::create_file_atomically(stage.path / "export.json", result.dump(2) + "\n");
    const auto lock_hash = sha256(modules::resolve(catalog, active.document).dump());
    return with_project_snapshot(root, [&](const ProjectSnapshot& now) {
        if (now.revision != active.revision || now.document != active.document ||
            make_content(root, now.document, now.revision, true).hash != content.hash ||
            sha256(modules::resolve(catalog, now.document).dump()) != lock_hash)
            throw ValidationError("E_STALE_REVISION", "", "프로젝트가 변경되어 내보내기를 중단했습니다.");
        if (progress) progress(BuildStep::publish);
        fs::rename(stage.path, folder);
        stage.path.clear();
        return result;
    });
}
} // namespace maha::commands
