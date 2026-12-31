#include "engine/commands/launch.hpp"
#include "engine/commands/native_game.hpp"
#include "engine/commands/game_tools.hpp"
#include "engine/commands/project.hpp"
#include "engine/commands/movement_speed.hpp"
#include "engine/modules/parameters.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/commands/authoring.hpp"

#include "engine/assets/ready.hpp"
#include "engine/assets/render_asset.hpp"
#include "engine/assets/vfx_catalog.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/render/toon_material.hpp"
#include "engine/world/world.hpp"

#ifdef MAHA_STYLE_BUILD_PREFLIGHT
#include "modules/maha.render.pbr/pbr.hpp"
#include "modules/maha.render.toon/toon.hpp"
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <system_error>
#include <vector>

namespace maha::commands {
namespace {

namespace fs = std::filesystem;
using modules::Json;
using modules::ValidationError;

constexpr unsigned studio_player_version = 4;
constexpr const char* vfx_files[] = {"libaetherfx.dll", "LICENSE-AetherFX.txt"};
const fs::path source_root = fs::u8path(MAHA_SOURCE_ROOT);
const fs::path cmake_exe = fs::u8path(MAHA_CMAKE_COMMAND);

struct CloseHandleDeleter {
    void operator()(void* value) const { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
using NativeHandle = std::unique_ptr<void, CloseHandleDeleter>;

std::atomic_bool agent_cancel_requested{};

BOOL WINAPI on_agent_console_control(DWORD control)
{
    if (control != CTRL_C_EVENT && control != CTRL_BREAK_EVENT) return FALSE;
    agent_cancel_requested.store(true, std::memory_order_relaxed);
    return TRUE;
}

class AgentConsoleCancellation {
public:
    explicit AgentConsoleCancellation(bool enabled)
    {
        if (enabled) {
            agent_cancel_requested.store(false, std::memory_order_relaxed);
            registered_ = SetConsoleCtrlHandler(on_agent_console_control, TRUE) != FALSE;
        }
    }

    ~AgentConsoleCancellation()
    {
        if (registered_) SetConsoleCtrlHandler(on_agent_console_control, FALSE);
    }

    AgentConsoleCancellation(const AgentConsoleCancellation&) = delete;
    AgentConsoleCancellation& operator=(const AgentConsoleCancellation&) = delete;

private:
    bool registered_{};
};

DWORD wait_for_agent(HANDLE process, const fs::path& cancel_file, DWORD budget, std::stop_token stop,
                     const std::function<void()>& pulse)
{
    auto deadline = GetTickCount64() + budget;
    bool cancelling = false;
    for (;;) {
        const DWORD result = WaitForSingleObject(process, 100);
        if (result != WAIT_TIMEOUT) return result;
        const auto now = GetTickCount64();
        if (stop.stop_requested()) throw ValidationError("E_CANCELLED", "", "Studio request cancelled");
        if (pulse) pulse();
        if (!cancelling && agent_cancel_requested.load(std::memory_order_relaxed)) {
            NativeHandle request(CreateFileW(cancel_file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                             CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr));
            if (request.get() == INVALID_HANDLE_VALUE) {
                throw ValidationError("E_CANCELLED", "", "Cannot forward the cancellation request to AgentHost");
            }
            cancelling = true;
            // The in-flight apply and its recovery may each require a native build.
            deadline = now + (budget > 180'000 ? 780'000 : 65'000);
        } else if (now >= deadline) {
            return result;
        }
    }
}

std::string path_text(const fs::path& path)
{
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}

std::string read_all(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw ValidationError("E_IO", path_text(path), "Cannot read file");
    // Inspect verifies the Player executable too. Read in blocks even on Debug builds.
    std::string bytes;
    std::array<char, 65536> buffer;
    while (input.read(buffer.data(), buffer.size()) || input.gcount() > 0) {
        bytes.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
    }
    if (!input.eof() || input.bad()) throw ValidationError("E_IO", path_text(path), "Incomplete file read");
    return bytes;
}

std::wstring quote_argument(std::wstring_view argument)
{
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (wchar_t character : argument) {
        if (character == L'\\') {
            ++slashes;
        } else {
            result.append(character == L'"' ? 2 * slashes + 1 : slashes, L'\\');
            result += character;
            slashes = 0;
        }
    }
    result.append(2 * slashes, L'\\');
    result += L'"';
    return result;
}

DWORD wait_for_studio_player(HANDLE process, const std::stop_token& stop)
{
    // A child window can be in a synchronous send to the editor while the editor itself is closing.
    while (!stop.stop_requested()) {
        const auto wait = WaitForSingleObject(process, 100);
        if (wait != WAIT_TIMEOUT) return wait;
    }
    return WaitForSingleObject(process, 3'000);
}

DWORD run_process(const fs::path& executable, const std::vector<std::wstring>& arguments,
                  const fs::path& working, const fs::path& log, const fs::path& error_log,
                  std::optional<std::string_view> agent_input = std::nullopt, DWORD process_timeout = INFINITE,
                  const StudioRun* studio = nullptr, std::stop_token stop = {}, const std::function<void()>& pulse = {})
{
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    const DWORD output_sharing = FILE_SHARE_READ | (agent_input ? FILE_SHARE_DELETE : 0);
    NativeHandle output(CreateFileW(log.c_str(), GENERIC_WRITE, output_sharing, &security, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
    NativeHandle input;
    NativeHandle error_output;
    if (agent_input) {
        // File-backed stdin avoids blocking on a child that exits before reading its prompt.
        const auto prompt = log.parent_path() / "stdin";
        input.reset(CreateFileW(prompt.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &security, CREATE_NEW,
                                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
        error_output.reset(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    } else {
        input.reset(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    }
    if (!agent_input && !error_log.empty()) {
        error_output.reset(CreateFileW(error_log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    }
    if (output.get() == INVALID_HANDLE_VALUE || input.get() == INVALID_HANDLE_VALUE
        || error_output.get() == INVALID_HANDLE_VALUE) {
        throw ValidationError("E_IO", path_text(log), "Cannot open process redirection");
    }
    if (agent_input) {
        DWORD written{};
        if (!WriteFile(input.get(), agent_input->data(), static_cast<DWORD>(agent_input->size()), &written, nullptr)
            || written != agent_input->size() || !SetFilePointerEx(input.get(), LARGE_INTEGER{}, nullptr, FILE_BEGIN)) {
            throw ValidationError("E_IO", "", "Cannot prepare AgentHost input");
        }
    }
    std::wstring line = quote_argument(executable.native());
    for (const auto& argument : arguments) {
        line += L' ';
        line += quote_argument(argument);
    }

    SIZE_T attribute_size{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<std::byte> attribute_buffer(attribute_size);
    const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_buffer.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size)) {
        throw ValidationError("E_PROCESS", path_text(executable), "Cannot initialize process attributes");
    }
    const std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)>
        attribute_scope(attributes, &DeleteProcThreadAttributeList);
    std::array<HANDLE, 4> handles{input.get(), output.get(), error_output.get()};
    auto count = error_output ? 3 : 2;
    if (studio) {
        handles[count++] = studio->channel;
        line += L" " + std::to_wstring(reinterpret_cast<std::uintptr_t>(studio->channel));
    }
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                   static_cast<SIZE_T>(count) * sizeof(HANDLE), nullptr, nullptr)) {
        throw ValidationError("E_PROCESS", path_text(executable), "Cannot restrict inherited process handles");
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = output.get();
    startup.StartupInfo.hStdError = error_output ? error_output.get() : output.get();
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    const AgentConsoleCancellation console_control(agent_input.has_value() && !stop.stop_possible());
    DWORD creation = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT;
    NativeHandle job;
    if (agent_input || studio) {
        job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            throw ValidationError("E_PROCESS", "", "Cannot bind child lifetime to its parent");
        }
        creation |= CREATE_SUSPENDED;
    }
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE,
                        creation,
                        nullptr, working.c_str(), &startup.StartupInfo, &process)) {
        throw ValidationError("E_PROCESS", path_text(executable),
                              "Cannot start process, Win32 error " + std::to_string(GetLastError()));
    }
    NativeHandle handle(process.hProcess);
    NativeHandle thread(process.hThread);
    if (job && (!AssignProcessToJobObject(job.get(), handle.get()) || ResumeThread(thread.get()) == DWORD(-1))) {
        TerminateProcess(handle.get(), 1);
        throw ValidationError("E_PROCESS", "", "Cannot start isolated child process");
    }
    const auto wait = studio ? wait_for_studio_player(handle.get(), studio->stop)
        : agent_input ? wait_for_agent(handle.get(), log.parent_path() / "cancel", process_timeout, stop, pulse)
                      : WaitForSingleObject(handle.get(), process_timeout);
    if (wait == WAIT_TIMEOUT) {
        if (!agent_input) {
            TerminateProcess(handle.get(), 1);
            WaitForSingleObject(handle.get(), 5000);
            throw ValidationError("E_TIMEOUT", path_text(executable),
                                  studio ? "Player did not stop in time" : "Player verification timed out");
        }
        if (agent_cancel_requested.load(std::memory_order_relaxed)) {
            throw ValidationError("E_CANCELLED", "", "AgentHost did not finish cancelling within the grace period");
        }
        throw ValidationError("E_TIMEOUT", path_text(log), "AgentHost process timed out");
    }
    DWORD exit_code{};
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(handle.get(), &exit_code)) {
        throw ValidationError("E_PROCESS", path_text(executable), "Cannot wait for child exit");
    }
    return exit_code;
}

void require_success(const fs::path& executable, const std::vector<std::wstring>& arguments,
                     const fs::path& working, const fs::path& log, const fs::path& error_log = {},
                     DWORD process_timeout = INFINITE, const StudioRun* studio = nullptr)
{
    const auto code = run_process(executable, arguments, working, log, error_log, std::nullopt, process_timeout, studio);
    if (code != 0) {
        throw ValidationError("E_PROCESS", path_text(error_log.empty() ? log : error_log),
                              "Child process failed with exit code " + std::to_string(code));
    }
}

std::string build_configuration(std::string_view configuration, PlayerTarget target)
{
    if (target == PlayerTarget::studio) {
        if (configuration != "development")
            throw ValidationError("E_ARGUMENT", "--configuration", "Studio requires a development Player");
        // Keep the development preset's embedded controls with optimized native code.
        return "Release";
    }
    if (configuration == "development" || configuration == "tests") return "Debug";
    if (configuration == "shipping") return "Release";
    throw ValidationError("E_ARGUMENT", "--configuration", "Expected development, tests or shipping");
}

fs::path artifact_path(const fs::path& build_dir, std::string_view mode)
{
    return build_dir / "artifacts" / mode / "maha_foundation_player.exe";
}

std::string movement_base_sha256(Json project)
{
    project.at("settings").erase("movement_speed");
    return modules::sha256(project.dump());
}

bool same_native_selection(Json built, Json requested)
{
    built.erase("input_sha256");
    requested.erase("input_sha256");
    return built == requested;
}

struct AgentFiles {
    fs::path directory = fs::temp_directory_path() / ("maha-ask-" + kernel::Uuid::generate().str());

    AgentFiles()
    {
        if (!fs::create_directory(directory)) {
            throw ValidationError("E_IO", "", "Cannot create private AgentHost workspace");
        }
    }

    ~AgentFiles()
    {
        std::error_code ignored;
        fs::remove(directory / "stdin", ignored);
        fs::remove(directory / "reply.json", ignored);
        fs::remove(directory / "cancel", ignored);
        fs::remove(directory, ignored);
    }
};

[[noreturn]] void reject_agent(const Json& reply, const fs::path& journal)
{
    const auto code = reply.find("code");
    const auto value = code != reply.end() && code->is_string() ? code->get<std::string>() : "";
    constexpr std::pair<std::string_view, std::string_view> diagnostics[]{
        {"E_AUTH", "Sign in to Codex with ChatGPT using codex login"},
        {"E_QUOTA", "Codex ChatGPT usage quota is exhausted"},
        {"E_RATE", "Codex reported a temporary request limit"},
        {"E_NETWORK", "Codex did not complete the request"},
        {"E_PROTOCOL", "Codex did not return a valid proposal"},
        {"E_CANCELLED", "AgentHost request was cancelled"},
        {"E_TIMEOUT", "AgentHost request timed out"},
        {"E_UNSUPPORTED", "The requested change is outside the selected profile's capabilities"},
        {"E_UNCHANGED", "The project already has the requested settings"},
        {"E_ARGUMENT", "Expected a request ID and a short change request"},
        {"E_PERMISSION", "The selected Player did not authorize this change"},
        {"E_SETTINGS", "The proposed setting is outside the valid range"},
        {"E_CANDIDATE", "The Player rejected the proposed change"},
        {"E_REQUEST_REUSED", "This request ID is already in use"},
        {"E_REQUEST_ID", "Invalid AgentHost request ID"},
        {"E_STALE_REVISION", "The project changed during the AgentHost request"},
        {"E_WIKI_STALE", "Game or design notes changed during the AgentHost request"},
        {"E_WIKI_PRIVATE", "AI access to the game notes was disabled"},
        {"E_WIKI_OFF", "The game Wiki was disconnected"},
        {"E_PLAN_CHANGED", "The project inputs changed after the proposal"},
        {"E_PROCESS", "A build or Player process failed during verification"},
        {"E_ACTION_SMOKE", "The candidate did not render the expected DX12 frames"},
        {"E_BUSY", "The project is busy with another transaction"},
        {"E_BUILD_STALE", "The current build does not match the project"},
    };
    for (const auto& [known, message] : diagnostics) {
        if (known == value) throw ValidationError(std::string(known), path_text(journal), std::string(message));
    }
    throw ValidationError("E_AGENT", path_text(journal), "AgentHost could not apply the request");
}

struct VerifiedPlayer {
    Json receipt;
    Json lock;
    fs::path directory;
    fs::path executable;
    std::string cmake_config;
};

VerifiedPlayer verify_player(Json receipt, const fs::path& receipt_path)
{
    const auto id = receipt.at("build_id").get<std::string>();
    const auto parsed_id = kernel::Uuid::parse(id);
    if (!parsed_id || parsed_id->str() != id) {
        throw ValidationError("E_BUILD_STALE", path_text(receipt_path), "Invalid build ID");
    }
    const auto build_dir = source_root / "out" / "player-build" / id;
    // Older receipts used the default CMake configuration for their preset.
    const auto& configuration = receipt.at("configuration").get_ref<const std::string&>();
    const auto recorded_mode = receipt.find("cmake_config");
    const auto target = configuration == "development" && recorded_mode != receipt.end() && *recorded_mode == "Release"
        ? PlayerTarget::studio : PlayerTarget::standard;
    const auto mode = build_configuration(configuration, target);
    if (recorded_mode != receipt.end() && *recorded_mode != mode) {
        throw ValidationError("E_BUILD_STALE", path_text(receipt_path), "Invalid Player build configuration");
    }
    const auto asset = artifact_path(build_dir, mode);
    auto lock = modules::read_document(build_dir / "selected.lock.json", modules::DocumentKind::lock);
    if (!receipt.at("revision").is_number_unsigned() || receipt.at("engine_build_id") != receipt.at("artifact_sha256")
        || modules::sha256(read_all(asset)) != receipt.at("artifact_sha256").get<std::string>()
        || modules::sha256(lock.dump()) != receipt.at("lock_sha256").get<std::string>()) {
        throw ValidationError("E_BUILD_STALE", path_text(build_dir), "Build artifact or selected lock changed");
    }
    if (receipt.contains("aetherfx")) {
        for (auto file : vfx_files) {
            const auto path = asset.parent_path() / file;
            if (!assets::ordinary_path(path, false) ||
                modules::sha256(read_all(path)) != receipt.at("aetherfx").at(file).get_ref<const std::string&>()) {
                throw ValidationError("E_BUILD_STALE", path_text(path), "AetherFX runtime changed since build");
            }
        }
    }
    return {std::move(receipt), std::move(lock), build_dir, asset, mode};
}

VerifiedPlayer cached_player(const fs::path& root)
{
    const auto receipt_path = root / ".maha" / "build.json";
    return verify_player(Json::parse(read_all(receipt_path)), receipt_path);
}

std::string verified_scene_build_lock(const VerifiedPlayer& player)
{
    const auto& receipt = player.receipt;
    const auto built_lock_file = player.directory / "built.lock.json";
    const auto built_lock_bytes = read_all(built_lock_file);
    const auto toolchain = read_all(source_root / "toolchain.lock.json");
    if (modules::sha256(built_lock_bytes) != receipt.value("built_lock_sha256", std::string{})
        || modules::sha256(toolchain) != receipt.value("toolchain_lock_hash", std::string{})) {
        throw ValidationError("E_BUILD_STALE", path_text(built_lock_file), "Build lock or toolchain changed");
    }
    const auto& artifact_hash = receipt.at("artifact_sha256");
    auto expected_built_lock = player.lock;
    expected_built_lock["status"] = "built";
    expected_built_lock["engine_build_id"] = artifact_hash;
    expected_built_lock["toolchain_lock_hash"] = receipt.at("toolchain_lock_hash");
    expected_built_lock["luau_revision"] = Json::parse(toolchain).at("luau").at("revision");
    for (auto& module : expected_built_lock.at("modules")) module["native_build_id"] = artifact_hash;
    if (modules::parse_document(built_lock_bytes, modules::DocumentKind::lock, path_text(built_lock_file))
        != expected_built_lock) {
        throw ValidationError("E_BUILD_STALE", path_text(built_lock_file), "Built lock does not match the verified selection");
    }
    return built_lock_bytes;
}

bool matches_build(const VerifiedPlayer& player, const ProjectSnapshot& project, const Json& lock)
{
    return player.receipt.at("revision") == project.revision && player.lock == lock;
}

bool reusable_movement_build(const VerifiedPlayer& player, const ProjectSnapshot& project, const Json& lock)
{
    const auto profile = player.receipt.find("movement_base_sha256");
    return lock.at("project_profile") == "foundation.primitive" && profile != player.receipt.end()
        && profile->is_string() && *profile == movement_base_sha256(project.document)
        && same_native_selection(player.lock, lock);
}

bool same_combat_script_base(Json active, Json candidate)
{
    auto& before = active.at("settings");
    auto& after = candidate.at("settings");
    if (!before.contains("combat") || !before.at("combat").is_object()
        || !after.contains("combat") || !after.at("combat").is_object()) return false;
    before.at("combat").erase("script");
    after.at("combat").erase("script");
    before.at("combat").erase("gameplay");
    after.at("combat").erase("gameplay");
    return active == candidate;
}

Json primitive_request(const fs::path& root, const ProjectSnapshot& project, const RunOptions& options)
{
    const auto local_scene = root / "primitive.scene.json";
    const auto& profile = project.document.at("preset").at("id").get_ref<const std::string&>();
    const auto scene = modules::is_action_profile(profile) ? action_scene(root, project.document) : fs::exists(local_scene) ? local_scene :
        source_root / "tests" / "fixtures" / "foundation" / "primitive.scene.json";
    const auto& settings = project.document.at("settings");
    if (modules::is_action_profile(profile) && (!settings.contains("arena") || !settings.at("arena").is_object())) {
        throw ValidationError("E_ARENA_CONFIG", "/settings/arena", "An action profile requires arena settings");
    }
    const auto speed = configured_movement_speed(settings);
    Json request{{"scene", path_text(scene)}, {"asset_project", path_text(root)},
                 {"revision", project.revision}, {"movement_speed", speed},
                 {"ticks", options.ticks}, {"headless", options.headless}, {"gpu_debug", options.gpu_debug}};
    if (options.benchmark_seconds) {
        request["benchmark_seconds"] = options.benchmark_seconds;
        request["warmup_seconds"] = options.warmup_seconds;
    }
    if (options.debug_overlay) request["debug_overlay"] = true;
    if (options.software_dx12) request["software_dx12"] = true;
    if (settings.contains("character_presentation")) request["character_presentation"] = settings.at("character_presentation");
    if (settings.contains("pbr")) request["pbr"] = settings.at("pbr");
    if (settings.contains("toon")) request["toon"] = settings.at("toon");
    if (settings.contains("navigation_goal")) request["navigation_goal"] = settings.at("navigation_goal");
    if (!options.capture.empty()) request["capture"] = path_text(fs::absolute(options.capture));
    if (settings.contains("combat")) request["combat"] = settings.at("combat");
    if (settings.contains("arena")) request["arena"] = settings.at("arena");
    return request;
}

void apply_runtime_settings(Json& request, const modules::Catalog& catalog, const Json& project, const Json& selected)
{
    const auto fields = modules::module_parameters(catalog, project, selected);
    request["module_settings"] = modules::runtime_parameters(fields);
    if (fields.contains("damage")) request["combat"]["rules"]["damage"] = fields.at("damage").at("value");
}

fs::path request_scene(const Json& request)
{
    return fs::u8path(request.at("scene").get_ref<const std::string&>());
}

bool validate_style_configuration(const Json& project, const fs::path& root)
{
#ifdef MAHA_STYLE_BUILD_PREFLIGHT
    const auto style = project.at("bindings").value("render.style", "");
    if (style == pbr::pbr_module) {
        const auto checked = pbr::configure(project.at("settings"), root);
        if (!checked) {
            const auto& error = checked.error();
            throw ValidationError(error.code, error.path, error.message);
        }
    } else if (style == toon::module_id) {
        const auto checked = toon::configure(project.at("settings"));
        if (!checked) {
            const auto& error = checked.error();
            throw ValidationError(error.code, error.path, error.message);
        }
        return true;
    }
#endif
    return false;
}

void validate_scene(const fs::path& scene, const fs::path& asset_project, const Json* project = nullptr,
    std::set<std::string>* referenced_assets = nullptr)
{
    const auto needs_toon_material = project && validate_style_configuration(*project, asset_project);
    std::map<std::string, bool> ready;
    const auto authored = world::AuthoringWorld::load(scene, [&](const kernel::Uuid& asset) {
        auto [entry, inserted] = ready.try_emplace(asset.str(), false);
        if (!inserted) return entry->second;
        const auto candidate = assets::read_ready_asset(asset_project, asset);
        if (candidate && needs_toon_material) {
            const auto instance = assets::load_render_asset(*candidate);
            const auto& geometry = *instance.geometry;
            for (const auto& part : instance.parts) {
                const auto& variant = geometry.materials[geometry.primitives[part.primitive].material].toon;
                if (!variant || !render::valid_toon_material(*variant)) {
                    throw ValidationError("E_RENDER_TOON_MATERIAL", asset.str(), "Scene mesh is missing a valid Toon material variant");
                }
            }
        }
        entry->second = candidate.has_value();
        if (candidate && referenced_assets) referenced_assets->insert(asset.str());
        return entry->second;
    });
    if (!authored) {
        const auto& error = authored.error();
        throw ValidationError(error.code, error.path, error.message);
    }
}

// A reimport or an edit to the original scene can change playback without a new project revision.
std::string playback_digest(const fs::path& root, const Json& project, const fs::path& scene,
                            std::set<std::string> references)
{
    try {
        Json inputs{{"scene", modules::sha256(read_all(scene))}};
        const auto vfx = assets::read_vfx_catalog(root, project.at("settings"));
        if (!vfx.documents.empty()) inputs["vfx"] = vfx.active_manifest();
        const auto& settings = project.at("settings");
        if (settings.contains("combat") && settings.at("combat").contains("animation")) {
            const auto id = settings.at("combat").at("animation").at("asset_id").get<std::string>();
            const auto parsed = kernel::Uuid::parse(id);
            if (!parsed || parsed->str() != id) return {};
            if (references.insert(id).second && !assets::read_ready_asset(root, *parsed)) return {};
        }
        for (const auto& id : references) {
            const auto path = root / ".maha" / "assets" / "records" / (id + ".json");
            inputs["assets"][id] = modules::sha256(assets::read_file(path, assets::max_ready_bytes));
        }
        if (project.at("bindings").value("render.style", "") == "maha.render.pbr" &&
            settings.contains("pbr") && settings.at("pbr").contains("ibl")) {
            const auto path = root / fs::u8path(settings.at("pbr").at("ibl").get<std::string>());
            inputs["ibl"] = modules::sha256(assets::read_file(path, assets::max_metadata_bytes));
        }
        return modules::sha256(inputs.dump());
    } catch (const std::exception&) {
        return {};
    }
}

Json verification_record(const VerifiedPlayer& player, const ProjectSnapshot& active, std::string_view inputs,
                         const std::string& run_id, const Json& report, std::string_view log_bytes,
                         std::string_view session_bytes)
{
    const auto& receipt = player.receipt;
    const auto& lock = player.lock;
    const auto& order = lock.at("activation_order");
    if (inputs.empty() || receipt.at("revision") != active.revision ||
        (receipt.at("configuration") == "development" && receipt.at("studio_player_version") != studio_player_version) ||
        lock.at("target") != active.document.at("target") || lock.at("project_profile") != active.document.at("preset").at("id") ||
        report.at("service_invoked") != true || report.at("activation_order") != order ||
        report.at("registered_modules") != order || report.at("state").at("project_revision") != active.revision ||
        report.at("render_style").at("provider") != lock.at("bindings").at("render.style").at("provider") ||
        report.at("camera").at("provider") != lock.at("bindings").at("camera.primary").at("provider") ||
        std::ranges::find(order, Json("maha.render.dx12")) == order.end()) return nullptr;

    const auto& gpu = report.at("gpu");
    const auto& shared = gpu.at("shared_scene");
    const auto positive = [](const Json& n) { return n.is_number_unsigned() && n != 0; };
    if (gpu.at("software_adapter") != false || !gpu.at("errors").is_number_unsigned() || gpu.at("errors") != 0 ||
        gpu.at("adapter").get_ref<const std::string&>().empty() || !positive(gpu.at("submitted_frames")) ||
        !positive(shared.at("frames")) || shared.at("frames") > gpu.at("submitted_frames") ||
        !positive(shared.at("visible_mesh_draws")) || !positive(report.at("arena").at("process_id"))) return nullptr;

    verified_scene_build_lock(player);
    Json summary{{"verified", true}, {"project_id", active.document.at("project_id")}, {"revision", active.revision},
        {"target", lock.at("target")}, {"profile", lock.at("project_profile")}, {"run_id", run_id},
        {"build_id", receipt.at("build_id")}, {"engine_build_id", receipt.at("engine_build_id")},
        {"lock_sha256", receipt.at("lock_sha256")}, {"adapter", gpu.at("adapter")},
        {"submitted_frames", gpu.at("submitted_frames")}, {"errors", 0}, {"software_adapter", false}};
    return {{"schema_version", 1}, {"verification", std::move(summary)}, {"inputs_sha256", inputs},
        {"receipt_sha256", modules::sha256(receipt.dump())}, {"run_sha256", modules::sha256(log_bytes)},
        {"session_sha256", modules::sha256(session_bytes)}};
}

Json read_verification(const fs::path& root, const VerifiedPlayer& player, const ProjectSnapshot& active,
                       std::string_view inputs)
{
    const Json pending{{"verified", false}};
    const auto file = player.directory / "verification.json";
    if (inputs.empty() || !fs::is_regular_file(file)) return pending;
    const auto published_lock = root / "modules.lock.json";
    if ((active.revision || fs::exists(published_lock)) &&
        modules::read_document(published_lock, modules::DocumentKind::lock) != player.lock) return pending;
    const auto stored = Json::parse(assets::read_file(file, 64 * 1024));
    const auto id = stored.at("verification").at("run_id").get<std::string>();
    const auto parsed = kernel::Uuid::parse(id);
    if (!parsed || parsed->str() != id) return pending;
    const auto log = assets::read_file(player.directory / ("run-" + id + ".json"), assets::max_metadata_bytes);
    const auto session = assets::read_file(player.directory / ("session-" + id + ".json"), assets::max_metadata_bytes);
    if (stored.at("run_sha256") != modules::sha256(log) || stored.at("session_sha256") != modules::sha256(session))
        return pending;
    const auto expected = verification_record(player, active, inputs, id, Json::parse(log), log, session);
    return expected == stored ? expected.at("verification") : pending;
}

struct PackageStage {
    fs::path directory;

    explicit PackageStage(const fs::path& parent) : directory(parent / (".maha-package-" + kernel::Uuid::generate().str()))
    {
        if (!fs::create_directory(directory)) {
            throw ValidationError("E_PACKAGE", path_text(directory), "Cannot create package staging directory");
        }
    }

    ~PackageStage()
    {
        if (directory.empty()) return;
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }
};

void copy_package_assets(const fs::path& root, const fs::path& stage, const std::set<std::string>& ids)
{
    fs::path cache = ".maha/assets";
    std::set<std::string> objects;
    for (const auto& id : ids) {
        const auto asset_id = kernel::Uuid::parse(id);
        if (!asset_id) throw ValidationError("E_PACKAGE_ASSET", id, "Invalid referenced asset UUID");
        const auto source = assets::read_ready_asset(root, *asset_id);
        if (!source) throw ValidationError("E_PACKAGE_ASSET", id, "Referenced cooked asset is missing");
        const auto record = cache / "records" / (id + ".json");
        const auto key = source->record.at("key").get<std::string>();
        fs::create_directories(stage / record.parent_path());
        fs::copy_file(root / record, stage / record);
        if (objects.insert(key).second) {
            const auto object = cache / "objects" / key;
            fs::create_directories(stage / object);
            for (const auto* name : {"asset.json", "textures.rgba"}) {
                fs::copy_file(root / object / name, stage / object / name);
            }
        }
        const auto packaged = assets::read_ready_asset(stage, *asset_id);
        if (!packaged || packaged->record != source->record) {
            throw ValidationError("E_PACKAGE_ASSET", id, "Staged asset does not match the verified ready record");
        }
    }
}

void copy_package_ibl(const fs::path& root, const fs::path& stage, const Json& project, Json& session)
{
    if (project.at("bindings").value("render.style", "") != "maha.render.pbr" ||
        !session.contains("pbr") || !session.at("pbr").contains("ibl")) return;
    const auto relative = fs::u8path(session.at("pbr").at("ibl").get<std::string>());
    const auto original = fs::canonical(root / relative);
    const auto within = original.lexically_relative(fs::canonical(root));
    if (within.empty() || within.has_root_path() || *within.begin() == "..") {
        throw ValidationError("E_PACKAGE_ASSET", "settings.pbr.ibl", "Cooked IBL must belong to the project");
    }
    const fs::path packaged = "lighting/environment.ibl.json";
    fs::create_directories(stage / packaged.parent_path());
    fs::copy_file(original, stage / packaged);
    session["pbr"]["ibl"] = path_text(packaged);
}

Json package_files(const fs::path& stage)
{
    std::map<std::string, Json> files;
    for (const auto& entry : fs::recursive_directory_iterator(stage)) {
        if (!entry.is_regular_file()) continue;
        const auto relative = path_text(entry.path().lexically_relative(stage));
        files.emplace(relative, Json{{"sha256", modules::sha256(read_all(entry.path()))}, {"bytes", entry.file_size()}});
    }
    return files;
}

struct NativeBuildDirectory {
    fs::path path;
    NativeHandle lease;
};

NativeBuildDirectory action_compile_directory(const fs::path& artifact_directory, const Json& lock,
    std::string_view toolchain_hash, std::string_view configuration, bool use_vfx)
{
    if (configuration != "development" ||
        !modules::is_action_profile(lock.at("project_profile").get_ref<const std::string&>())) {
        return {artifact_directory, {}};
    }
    for (const auto* variable : {L"CMAKE_TOOLCHAIN_FILE", L"CMAKE_GENERATOR", L"CMAKE_GENERATOR_INSTANCE",
                                 L"CMAKE_GENERATOR_PLATFORM", L"CMAKE_GENERATOR_TOOLSET", L"CC", L"CXX",
                                 L"CFLAGS", L"CXXFLAGS", L"CL", L"_CL_", L"LDFLAGS"}) {
        if (GetEnvironmentVariableW(variable, nullptr, 0) != 0) {
            return {artifact_directory, {}};
        }
    }
    const Json inputs{{"order", lock.at("activation_order")}, {"modules", lock.at("modules")},
        {"configuration", configuration}, {"toolchain", toolchain_hash}, {"aetherfx", use_vfx}};
    const auto key = modules::sha256(inputs.dump());
    // MSBuild tracks resource and compiler paths below this directory using Win32-sized buffers.
    // A 24-character prefix can push the Release .lastbuildstate path to 260 characters
    // on the second save. The full key is still checked under the lease below.
    const auto directory = source_root / "out" / "p" / key.substr(0, 16);
    fs::create_directories(directory);
    NativeHandle lease(CreateFileW((directory / "build.lease").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (lease.get() == INVALID_HANDLE_VALUE) {
        return {artifact_directory, {}};
    }
    const auto identity = directory / "key.sha256";
    if (fs::exists(identity)) {
        if (read_all(identity) != key) return {artifact_directory, {}};
    } else {
        modules::replace_file_atomically(identity, key);
    }
    return {directory, std::move(lease)};
}

Json prepare_player(const fs::path& root, const modules::Catalog& catalog, const ProjectSnapshot& active,
                    const Json& lock, std::string_view configuration, PlayerTarget target, const BuildProgress& progress)
{
    if (native_game(active.document))
        throw ValidationError("E_GAME_RUNTIME", "", "Open this native game in MachStudio to build its Player");
    if (progress) progress(BuildStep::configure);
    const auto mode = build_configuration(configuration, target);
    for (const auto& module : lock.at("modules")) {
        const auto id = module.at("id").get<std::string>();
        if (module.at("kind") != "native") {
            throw ValidationError("E_UNSUPPORTED", id, "The Foundation Player currently executes native modules");
        }
        if (!fs::equivalent(catalog.packages.at(id).root, source_root / "modules" / fs::u8path(id))) {
            throw ValidationError("E_MODULE_SOURCE", id, "Native package source must be in the MachEngine source tree");
        }
    }
    const auto& profile = lock.at("project_profile").get_ref<const std::string&>();
    const bool scene_profile = modules::is_scene_profile(profile);
    if (scene_profile) validate_scene(request_scene(primitive_request(root, active, {})), root, &active.document);
    const auto toolchain_file = source_root / "toolchain.lock.json";
    const auto toolchain = read_all(toolchain_file);
    const auto toolchain_hash = modules::sha256(toolchain);
    const auto id = kernel::Uuid::generate().str();
    const auto build_dir = source_root / "out" / "player-build" / id;
    fs::create_directories(build_dir);
    const auto selected_lock = build_dir / "selected.lock.json";
    modules::write_lock(selected_lock, lock);
    const bool use_vfx = scene_profile && !assets::read_vfx_catalog(root, active.document.at("settings")).documents.empty();
    const auto compiler = action_compile_directory(build_dir, lock, toolchain_hash, configuration, use_vfx);

    const auto suffix = configuration == "tests" ? "build-test" : configuration;
    const auto preset = fs::u8path("windows-" + std::string(suffix)).native();
    std::cerr << "Configuring and building Win32 Player\n";
    require_success(cmake_exe, {L"--preset", preset, L"-B", compiler.path.native(),
        L"-DBUILD_TESTING=OFF", use_vfx ? L"-DMAHA_WITH_AETHERFX=ON" : L"-DMAHA_WITH_AETHERFX=OFF",
        L"-DMAHA_PLAYER_LOCK=" + selected_lock.native()},
        source_root, build_dir / "configure.log");
    if (progress) progress(BuildStep::compile);
    require_success(cmake_exe, {L"--build", compiler.path.native(), L"--config", fs::path(mode).native(),
        L"--target", L"maha_foundation_player"}, source_root, build_dir / "build.log");

    if (modules::sha256(read_all(toolchain_file)) != toolchain_hash) {
        throw ValidationError("E_BUILD_STALE", path_text(toolchain_file), "Toolchain changed during the build");
    }
    if (scene_profile) validate_scene(request_scene(primitive_request(root, active, {})), root, &active.document);
    const auto artifact = artifact_path(build_dir, mode);
    if (compiler.lease) {
        fs::create_directories(artifact.parent_path());
        fs::copy_file(artifact_path(compiler.path, mode), artifact);
    }
    const auto artifact_hash = modules::sha256(read_all(artifact));
    auto build_lock = lock;
    build_lock["status"] = "built";
    build_lock["engine_build_id"] = artifact_hash;
    build_lock["toolchain_lock_hash"] = toolchain_hash;
    for (auto& module : build_lock.at("modules")) {
        if (module.at("kind") == "native") module["native_build_id"] = artifact_hash;
        if (module.at("id") == "maha.script.luau") {
            build_lock["luau_revision"] = Json::parse(toolchain).at("luau").at("revision");
        }
    }
    const auto built_lock_file = build_dir / "built.lock.json";
    modules::write_lock(built_lock_file, build_lock);

    const auto selection_hash = modules::sha256(lock.dump());
    Json receipt = {
        {"artifact", path_text(artifact)}, {"artifact_sha256", artifact_hash}, {"engine_build_id", artifact_hash},
        {"build_id", id}, {"configuration", configuration}, {"cmake_config", mode},
        {"lock_sha256", selection_hash}, {"revision", active.revision},
        {"configure_log", path_text(build_dir / "configure.log")}, {"build_log", path_text(build_dir / "build.log")},
        {"build_lock", path_text(built_lock_file)}, {"built_lock_sha256", modules::sha256(read_all(built_lock_file))},
        {"toolchain_lock_hash", toolchain_hash}
    };
    if (use_vfx) {
        for (auto file : vfx_files) {
            const auto destination = artifact.parent_path() / file;
            if (compiler.lease) fs::copy_file(artifact_path(compiler.path, mode).parent_path() / file, destination);
            receipt["aetherfx"][file] = modules::sha256(read_all(destination));
        }
    }
    if (configuration == "development" && modules::is_action_profile(profile))
        receipt["studio_player_version"] = studio_player_version;
    if (scene_profile) {
        const auto source = Json::parse(read_all(compiler.path / "player-source.json"));
        for (const auto* key : {"source_revision", "source_dirty", "static_crt"}) receipt[key] = source.at(key);
    }
    if (profile == "foundation.primitive") {
        receipt["movement_base_sha256"] = movement_base_sha256(active.document);
    }
    return receipt;
}

Json launch_prepared_player(const fs::path& root, const ProjectSnapshot& active, const Json& lock, const modules::Catalog& catalog,
                           const VerifiedPlayer& player, const RunOptions& options, DWORD timeout = INFINITE, const char* script_path = nullptr)
{
    const auto lock_sha256 = modules::sha256(lock.dump());
    const auto& receipt = player.receipt;
    const auto& build_dir = player.directory;
    const auto run_id = kernel::Uuid::generate().str();
    std::string session_bytes, inputs;
    std::set<std::string> references;
    std::vector<std::wstring> arguments{(build_dir / "selected.lock.json").native()};
    if (modules::is_scene_profile(lock.at("project_profile").get_ref<const std::string&>())) {
        if (receipt.contains("aetherfx") != !assets::read_vfx_catalog(root, active.document.at("settings")).documents.empty())
            throw ValidationError("E_BUILD_STALE", "assets/vfx", "Rebuild the Player after enabling or disabling AetherFX");
        auto request = primitive_request(root, active, options);
        const auto& settings = active.document.at("settings");
        const auto& selected = lock.at("activation_order");
        const bool action = modules::is_action_profile(lock.at("project_profile").get_ref<const std::string&>());
        if (action) apply_runtime_settings(request, catalog, active.document, selected);
        if (options.headless && settings.contains("character_replay")
            && std::find(selected.begin(), selected.end(), "maha.move.character") != selected.end()) {
            request["character_replay"] = settings.at("character_replay");
        }
        const auto scene = request_scene(request);
        validate_scene(scene, root, nullptr, action ? &references : nullptr);
        if (action && !options.software_dx12) inputs = playback_digest(root, active.document, scene, references);
        const auto request_path = build_dir / ("session-" + run_id + ".json");
        session_bytes = request.dump() + '\n';
        modules::replace_file_atomically(request_path, session_bytes);
        arguments.push_back(request_path.native());
    } else if (options.ticks || options.gpu_debug || !options.capture.empty() || options.benchmark_seconds ||
               options.debug_overlay || options.software_dx12) {
        throw ValidationError("E_ARGUMENT", "", "Rendering options require a scene profile");
    }
    const auto log = build_dir / ("run-" + run_id + ".json");
    const auto error_log = build_dir / ("run-" + run_id + ".log");
    std::cerr << "Running the selected Win32 Player\n";
    try {
        require_success(player.executable, arguments, root, log, error_log, timeout, options.studio);
    } catch (const ValidationError& error) {
        if (script_path && error.code == "E_PROCESS" && fs::is_regular_file(error_log)) {
            const auto diagnostic = Json::parse(read_all(error_log), nullptr, false);
            if (diagnostic.is_object() && diagnostic.contains("code") && diagnostic.at("code").is_string() &&
                diagnostic.contains("message") && diagnostic.at("message").is_string()) {
                const auto code = diagnostic.at("code").get<std::string>();
                if (code.starts_with("E_SCRIPT_") || code.starts_with("E_COMBAT_")) {
                    auto detail = diagnostic.at("message").get<std::string>();
                    if (detail.starts_with(": ")) detail.erase(0,2);
                    throw ValidationError(code, script_path, detail.substr(0,2048));
                }
            }
        }
        throw;
    }
    const auto log_bytes = read_all(log);
    Json result;
    try {
        result = Json::parse(log_bytes);
    } catch (const Json::exception&) {
        throw ValidationError("E_PLAYER_OUTPUT", path_text(log), "Player did not return a valid JSON result");
    }
    if (result.contains("api_declarations")) {
        const auto declarations = build_dir / ("api-" + run_id + ".d.luau");
        const auto metadata = build_dir / ("api-" + run_id + ".json");
        const auto& declaration_bytes = result.at("api_declarations").get_ref<const std::string&>();
        const auto metadata_bytes = result.at("api").dump(2) + '\n';
        modules::replace_file_atomically(metadata, metadata_bytes);
        try {
            modules::replace_file_atomically(declarations, declaration_bytes);
        } catch (...) {
            std::error_code ignored;
            fs::remove(metadata, ignored);
            throw;
        }
        result.erase("api_declarations");
        result["api_files"] = {{"metadata", path_text(metadata)}, {"types", path_text(declarations)}};
    }
    result["run_log"] = path_text(log);
    result["run_diagnostics"] = path_text(error_log);
    result["revision"] = active.revision;
    result["build_id"] = receipt.at("build_id");
    result["engine_build_id"] = receipt.at("engine_build_id");
    result["lock_sha256"] = lock_sha256;
    for (const auto* key : {"source_revision", "source_dirty", "toolchain_lock_hash", "built_lock_sha256"}) {
        if (receipt.contains(key)) result[key] = receipt.at(key);
    }
    result["verification"] = {{"verified", false}};
    if (!inputs.empty() && result.contains("gpu")) {
        // Prepared changes use their own build directory until the journal publishes the matching receipt.
        try {
            const auto evidence = verification_record(player, active, inputs, run_id, result, log_bytes, session_bytes);
            if (!evidence.is_null() && inputs == playback_digest(root, active.document,
                action_scene(root, active.document), references)) {
                modules::replace_file_atomically(build_dir / "verification.json", evidence.dump() + '\n');
                result["verification"] = evidence.at("verification");
            }
        } catch (const std::exception& error) {
            std::cerr << "Could not record Player verification: " << error.what() << '\n';
        }
    }
    return result;
}

}

void game_tools::invoke(const fs::path& executable, const std::vector<std::wstring>& arguments,
                        const fs::path& directory, const fs::path& log, std::uint32_t timeout_ms,
                        const StudioRun* studio)
{
    require_success(executable, arguments, directory, log, {}, timeout_ms, studio);
}

void game_tools::stage_assets(const fs::path& root, const fs::path& package, const std::set<std::string>& ids)
{
    copy_package_assets(root, package, ids);
}

BuildInspection inspect_build(const fs::path& project, const ProjectSnapshot& active, const Json& lock,
                              std::string_view verification_inputs)
{
    // A broken or obsolete receipt should not prevent opening the project to rebuild it.
    BuildInspection result;
    try {
        if (native_game(active.document)) return inspect_game(project, active, lock);
        if (!fs::is_regular_file(project / ".maha" / "build.json")) return result;
        const auto player = cached_player(project);
        if (!matches_build(player, active, lock)) return result;
        if (modules::is_scene_profile(lock.at("project_profile").get_ref<const std::string&>()) &&
            player.receipt.contains("aetherfx") != !assets::read_vfx_catalog(project, active.document.at("settings")).documents.empty()) return result;
        result.build = {{"build_id", player.receipt.at("build_id")}, {"engine_build_id", player.receipt.at("engine_build_id")},
                {"configuration", player.receipt.at("configuration")}, {"cmake_config", player.cmake_config},
                {"studio_ready", player.cmake_config == "Release" && player.receipt.contains("studio_player_version") &&
                    player.receipt.at("studio_player_version") == studio_player_version}};
        result.verification = read_verification(project, player, active, verification_inputs);
    } catch (const ValidationError&) {
    } catch (const Json::exception&) {
    } catch (const fs::filesystem_error&) {
    }
    return result;
}

Json build_player(const fs::path& project, const modules::Catalog& catalog, std::string_view configuration,
                  PlayerTarget target, const BuildProgress& progress)
{
    const auto root = fs::absolute(project);
    const auto active = snapshot_project(root);
    const auto lock = modules::resolve(catalog, active.document);
    auto receipt = prepare_player(root, catalog, active, lock, configuration, target, progress);
    if (progress) progress(BuildStep::publish);
    publish_build_receipt(root, catalog, receipt.at("lock_sha256").get_ref<const std::string&>(), receipt);
    return receipt;
}

Json run_player(const fs::path& project, const modules::Catalog& catalog, const RunOptions& options)
{
    const auto root = fs::absolute(project);
    auto active = snapshot_project(root);
    if (native_game(active.document))
        throw ValidationError("E_GAME_RUNTIME", "", "Open this native game in MachStudio to play it");
    const auto lock = modules::resolve(catalog, active.document);
    if (options.benchmark_seconds && !modules::is_action_profile(lock.at("project_profile").get_ref<const std::string&>())) {
        throw ValidationError("E_ARGUMENT", "--benchmark", "A benchmark requires an action profile");
    }
    const auto player = cached_player(root);
    if (options.studio) {
        if (active.revision != options.studio->revision) {
            throw ValidationError("E_STALE_REVISION", "", "Project changed before entering play mode");
        }
        if (player.receipt.value("studio_player_version", 0u) != studio_player_version)
            throw ValidationError("E_BUILD_STALE", "", "Rebuild the Studio Player for this editor version");
        if (!options.studio->channel || player.receipt.at("configuration") != "development" ||
            !modules::is_action_profile(lock.at("project_profile").get_ref<const std::string&>()) ||
            options.headless || options.software_dx12 || options.ticks || options.benchmark_seconds ||
            !options.capture.empty() || !options.candidate.empty()) {
            throw ValidationError("E_PLAY_MODE", "", "Embedded play requires an interactive development action build");
        }
    }
    const auto primitive = lock.at("project_profile") == "foundation.primitive";
    const auto reusable = reusable_movement_build(player, active, lock);
    if (!matches_build(player, active, lock) && !reusable) {
        throw ValidationError("E_BUILD_STALE", path_text(root / ".maha" / "build.json"),
                              "Project or selected package content changed");
    }
    if (primitive && (options.reuse_native || !options.candidate.empty()) && !reusable) {
        throw ValidationError("E_BUILD_STALE", path_text(root / ".maha" / "build.json"),
                              "Build this project before previewing settings changes");
    }
    if (!options.candidate.empty()) {
        if (!primitive) {
            throw ValidationError("E_CANDIDATE", path_text(options.candidate), "Candidates require foundation.primitive");
        }
        auto candidate = modules::read_document(options.candidate, modules::DocumentKind::project);
        const auto& activated = lock.at("activation_order");
        const bool combat_preview = std::find(activated.begin(), activated.end(), "maha.combat.melee") != activated.end()
            && same_combat_script_base(active.document, candidate);
        if ((!combat_preview && player.receipt.at("movement_base_sha256") != movement_base_sha256(candidate))
            || !same_native_selection(lock, modules::resolve(catalog, candidate))) {
            throw ValidationError("E_CANDIDATE", path_text(options.candidate),
                                  "A candidate may change only the primitive movement speed or selected melee and gameplay scripts");
        }
        active.document = std::move(candidate);
    }
    if (options.reuse_native && !primitive) {
        throw ValidationError("E_ARGUMENT", "--reuse-native", "Native movement reuse requires foundation.primitive");
    }
    return launch_prepared_player(root, active, lock, catalog, player, options);
}

Json run_prepared(const std::filesystem::path& root, const modules::Catalog& catalog, const Json& candidate, const Json& lock,
                  const Json& receipt, const StudioRun& studio)
{
    if (receipt.value("studio_player_version", 0u) != studio_player_version)
        throw ValidationError("E_BUILD_STALE", "", "Rebuild the Studio Player for this editor version");
    if (!studio.channel || receipt.at("configuration") != "development" ||
        !modules::is_action_profile(lock.at("project_profile").get_ref<const std::string&>()) ||
        candidate.at("preset").at("id") != lock.at("project_profile")) {
        throw ValidationError("E_PLAY_MODE", "", "A prepared Studio action build is required");
    }
    const ProjectSnapshot active{candidate, studio.revision};
    const auto player = verify_player(receipt, root);
    if (!matches_build(player, active, lock))
        throw ValidationError("E_BUILD_STALE", "", "Reload candidate and receipt do not match");
    validate_action_candidate(root, candidate);
    return launch_prepared_player(root, active, lock, catalog, player, RunOptions{.studio = &studio});
}

void validate_action_candidate(const fs::path& project, const Json& candidate, std::string* verification_inputs)
{
    const auto& profile = candidate.at("preset").at("id").get_ref<const std::string&>();
    if (!modules::is_action_profile(profile)) {
        throw ValidationError("E_PROFILE", "/preset/id", "An action preset is required for arena validation");
    }
    const auto root = fs::absolute(project);
    const auto request = primitive_request(root, ProjectSnapshot{candidate, 0}, {});
    const auto scene = request_scene(request);
    std::set<std::string> references;
    validate_scene(scene, root, &candidate, verification_inputs ? &references : nullptr);
    if (const auto* game = native_game(candidate)) {
        validate_game_data(*game);
        validate_game_roles(*game, Json::parse(read_all(scene)));
    }
    if (candidate.at("settings").contains("editor")) {
        validate_prefabs(Json::parse(read_all(scene)), candidate.at("settings"));
    }
    if (verification_inputs) *verification_inputs = playback_digest(root, candidate, scene, std::move(references));
}

PreparedChange prepare_action_change(const fs::path& project, const modules::Catalog& catalog, const Json& candidate,
                                     const Json& lock, std::uint64_t next_revision, bool software_dx12, PlayerTarget target,
                                     const BuildProgress& progress)
{
    const auto& profile = candidate.at("preset").at("id").get_ref<const std::string&>();
    if (!modules::is_action_profile(profile) || lock.at("project_profile") != profile) {
        throw ValidationError("E_PROFILE", "/preset/id", "An action candidate must match its resolved profile");
    }
    const auto root = fs::absolute(project);
    const ProjectSnapshot active{candidate, next_revision};
    auto build = prepare_player(root, catalog, active, lock, "development", target, progress);
    if (progress) progress(BuildStep::verify);
    const auto built_lock = fs::u8path(build.at("build_lock").get_ref<const std::string&>());
    const auto verified = verify_player(build, built_lock);
    const auto capture = verified.directory / "candidate.bmp";
    // The project lease still protects the old document until the preparation callback returns.
    const auto original = modules::read_document(root / "project.maha.json", modules::DocumentKind::project);
    const auto script = [](const Json& doc, const char* key) {
        return doc.at("settings").value("combat", Json::object()).value(key, Json(nullptr));
    };
    const char* script_path = nullptr;
    if (script(original, "gameplay") != script(candidate, "gameplay")) script_path = "/settings/combat/gameplay";
    else if (script(original, "script") != script(candidate, "script")) script_path = "/settings/combat/script";
    const auto creative = script(original, "effects") != script(candidate, "effects") ||
                          script(original, "animation") != script(candidate, "animation");
    const std::uint64_t smoke_ticks = script_path || creative ? 180 : 2;
    auto player = launch_prepared_player(root, active, lock, catalog, verified,
        {.headless = true, .software_dx12 = software_dx12, .ticks = smoke_ticks, .capture = capture}, smoke_ticks > 2 ? 90'000 : 30'000, script_path);
    const auto& log = player.at("run_log").get_ref<const std::string&>();
    const auto gpu = player.value("gpu", Json::object());
    const auto shared = gpu.value("shared_scene", Json::object());
    const auto arena = player.value("arena", Json::object());
    const auto snapshot = player.value("render_snapshot", Json::object());
    std::error_code capture_error;
    const auto capture_bytes = fs::file_size(capture, capture_error);
    if (player.value("ticks", std::uint64_t{}) != smoke_ticks ||
        player.value("capture_tick", std::uint64_t{}) != smoke_ticks ||
        snapshot.value("project_revision", std::uint64_t{}) != next_revision ||
        capture_error || capture_bytes <= 54 ||
        gpu.value("adapter", std::string{}).empty() || gpu.value("errors", -1) != 0 ||
        gpu.value("software_adapter", false) != software_dx12 ||
        gpu.value("submitted_frames", std::uint64_t{}) != smoke_ticks ||
        shared.value("frames", std::uint64_t{}) != smoke_ticks ||
        shared.value("visible_mesh_draws", std::uint64_t{}) == 0 || arena.value("process_id", std::uint32_t{}) == 0) {
        throw ValidationError("E_ACTION_SMOKE", log, "Candidate did not render and capture the expected DX12 arena frames");
    }
    validate_action_candidate(root, candidate);
    if (modules::resolve(catalog, candidate) != lock) {
        throw ValidationError("E_BUILD_STALE", path_text(built_lock), "Selected module content changed during candidate preparation");
    }
    return {std::move(build), std::move(player)};
}

Json package_player(const fs::path& project, const modules::Catalog& catalog, const fs::path& output, bool software_dx12)
{
    const auto root = fs::absolute(project);
    const auto destination = fs::absolute(output).lexically_normal();
    if (fs::exists(fs::symlink_status(destination))) {
        throw ValidationError("E_PACKAGE_EXISTS", path_text(destination), "Package destination already exists");
    }
    const auto active = snapshot_project(root);
    const auto lock = modules::resolve(catalog, active.document);
    const auto& profile = lock.at("project_profile").get_ref<const std::string&>();
    if (native_game(active.document))
        throw ValidationError("E_GAME_RUNTIME", "", "Use Windows export in MachStudio for this native game");
    if (!modules::is_scene_profile(profile)) {
        throw ValidationError("E_PACKAGE", "", "Packaging requires a scene profile");
    }
    const auto action = modules::is_action_profile(profile);
    if (software_dx12 && !action) throw ValidationError("E_ARGUMENT", "--software-dx12", "Action packaging is required");
    const auto player = cached_player(root);
    const auto& receipt = player.receipt;
    if (receipt.at("configuration") != "shipping" || receipt.value("static_crt", false) != true
        || !receipt.contains("source_revision") || !receipt.at("source_revision").is_string()
        || !receipt.contains("source_dirty") || !receipt.at("source_dirty").is_boolean()
        || (!matches_build(player, active, lock) && !reusable_movement_build(player, active, lock))) {
        throw ValidationError("E_BUILD_STALE", path_text(root), "Build this scene profile with the current shipping configuration");
    }

    const auto built_lock_bytes = verified_scene_build_lock(player);
    const auto& artifact_hash = receipt.at("artifact_sha256");

    auto session = primitive_request(root, active, {});
    if (action) apply_runtime_settings(session, catalog, active.document, lock.at("activation_order"));
    const auto scene = request_scene(session);
    session["scene"] = "primitive.scene.json";
    session["asset_project"] = ".";
    fs::create_directories(destination.parent_path());
    PackageStage stage(destination.parent_path());
    std::set<std::string> referenced_assets;
    const auto vfx = assets::read_vfx_catalog(root, active.document.at("settings"));
    if (receipt.contains("aetherfx") != !vfx.documents.empty())
        throw ValidationError("E_BUILD_STALE", "assets/vfx", "Rebuild the shipping Player after changing VFX support");
    if (!vfx.documents.empty()) {
        assets::stage_vfx(vfx, stage.directory);
        for (auto file : vfx_files) {
            const auto destination = stage.directory / file;
            fs::copy_file(player.executable.parent_path() / file, destination);
            if (modules::sha256(read_all(destination)) != receipt.at("aetherfx").at(file).get_ref<const std::string&>())
                throw ValidationError("E_BUILD_STALE", file, "AetherFX runtime changed during packaging");
        }
    }
    if (action) {
        validate_scene(scene, root, &active.document, &referenced_assets);
        if (session.contains("combat") && session.at("combat").contains("animation")) {
            referenced_assets.insert(session.at("combat").at("animation").at("asset_id").get<std::string>());
        }
        copy_package_assets(root, stage.directory, referenced_assets);
        copy_package_ibl(root, stage.directory, active.document, session);
        session["arena"].erase("replays");
    }
    const auto session_bytes = session.dump(2) + '\n';
    const auto executable = stage.directory / "MachEngine.exe";
    const auto packaged_lock = stage.directory / "modules.lock.json";
    const auto packaged_scene = stage.directory / "primitive.scene.json";
    fs::copy_file(player.executable, executable);
    if (modules::sha256(read_all(executable)) != artifact_hash.get<std::string>()) {
        throw ValidationError("E_BUILD_STALE", path_text(player.executable), "Player changed while staging the package");
    }
    fs::copy_file(scene, packaged_scene);
    validate_scene(packaged_scene, stage.directory);
    modules::replace_file_atomically(packaged_lock, built_lock_bytes);
    modules::replace_file_atomically(stage.directory / "session.json", session_bytes);
    fs::copy_file(player.directory / "_deps" / "luau-src" / "LICENSE.txt", stage.directory / "LICENSE-Luau.txt");
    fs::copy_file(player.directory / "_deps" / "nlohmann_json-src" / "LICENSE.MIT",
                  stage.directory / "LICENSE-nlohmann-json.txt");
    const auto& activated = player.lock.at("activation_order");
    if (std::ranges::find(activated, Json("maha.physics.jolt")) != activated.end()) {
        fs::copy_file(player.directory / "_deps" / "jolt-src" / "LICENSE", stage.directory / "LICENSE-Jolt.txt");
    }

    session["headless"] = true;
    const unsigned verification_ticks = action ? 2 : 1;
    session["ticks"] = verification_ticks;
    if (action) {
        session["capture"] = ".verify-frame.bmp";
        if (software_dx12) session["software_dx12"] = true;
    }
    const auto verify_session = stage.directory / ".verify-session.json";
    const auto verify_result = stage.directory / ".verify-result.json";
    const auto verify_errors = stage.directory / ".verify-errors.log";
    modules::replace_file_atomically(verify_session, session.dump(2) + '\n');
    require_success(executable, {packaged_lock.native(), verify_session.native()}, stage.directory,
                    verify_result, verify_errors, 30'000);
    const auto reported = Json::parse(read_all(verify_result));
    auto api = reported.at("api");
    const auto api_hash = api.at("sha256").get<std::string>();
    api.erase("sha256");
    if (reported.at("ticks") != verification_ticks || reported.at("state").at("project_revision") != active.revision
        || reported.at("service_invoked") != true || reported.at("activation_order") != activated
        || reported.at("registered_modules") != activated || reported.at("api_sha256") != api_hash
        || modules::sha256(api.dump() + '\n' + reported.at("api_declarations").get<std::string>()) != api_hash) {
        throw ValidationError("E_PACKAGE", path_text(destination), "Staged Player does not match the selected runtime and API");
    }
    if (action) {
        const auto& gpu = reported.at("gpu");
        const auto frame = stage.directory / ".verify-frame.bmp";
        if (gpu.at("submitted_frames") != verification_ticks || gpu.at("errors") != 0 ||
            gpu.at("software_adapter") != software_dx12 || reported.at("capture_tick") != verification_ticks ||
            gpu.at("shared_scene").at("visible_mesh_draws") == 0 || fs::file_size(frame) <= 54) {
            throw ValidationError("E_PACKAGE", path_text(destination), "Staged action Player did not render its cooked scene");
        }
        fs::remove(frame);
    }
    for (const auto& file : {verify_session, verify_result, verify_errors}) fs::remove(file);

    Json provenance{{"schema_version", 1}, {"build_revision", receipt.at("revision")},
        {"project_revision", active.revision}, {"api_sha256", api_hash}, {"activation_order", activated},
        {"registered_modules", reported.at("registered_modules")}, {"scene_sha256", modules::sha256(read_all(packaged_scene))},
        {"session_sha256", modules::sha256(session_bytes)}};
    for (const auto* key : {"build_id", "engine_build_id", "artifact_sha256", "toolchain_lock_hash",
                            "built_lock_sha256", "source_revision", "source_dirty", "static_crt"}) {
        provenance[key] = receipt.at(key);
    }
    modules::replace_file_atomically(stage.directory / "build.json", provenance.dump(2) + '\n');
    if (action) {
        const Json manifest{{"schema_version", 1}, {"profile", profile}, {"build", provenance},
            {"asset_ids", referenced_assets}, {"files", package_files(stage.directory)},
            {"native_verification", reported.at("gpu")}};
        const auto bytes = manifest.dump(2) + '\n';
        modules::replace_file_atomically(stage.directory / "package_manifest.json", bytes);
        provenance["package_manifest_sha256"] = modules::sha256(bytes);
    }
    const auto latest = snapshot_project(root);
    if (latest.revision != active.revision || latest.document != active.document
        || assets::read_vfx_catalog(root, active.document.at("settings")).active_manifest() != vfx.active_manifest()
        || Json::parse(read_all(root / ".maha" / "build.json")) != receipt) {
        throw ValidationError("E_BUILD_STALE", path_text(root), "Project or build changed while staging the package");
    }
    modules::publish_path_no_replace(stage.directory, destination);
    stage.directory.clear();
    provenance["package"] = path_text(destination);
    provenance["revision"] = active.revision;
    return provenance;
}

Json wiki_request(const fs::path& project, const Json& saved, Json action, std::string_view event)
{
    const auto& revision = saved.at("revision");
    auto proof = saved.at("verification");
    // A live session may use a different build. Only report a receipt for the saved revision.
    if (!proof.value("verified", false) || !proof.contains("revision") || proof.at("revision") != revision)
        proof = nullptr;
    auto parameters = Json::object();
    if (saved.contains("parameters")) for (const auto& [key, field] : saved.at("parameters").items()) {
        const auto& value = field.at("value");
        if (value.is_boolean() || value.is_number() || key == "movement_mode" || key == "aim_mode")
            parameters[key] = field.value("enabled", true) ? value : Json(nullptr);
    }
    return {{"project", path_text(project)}, {"id", saved.at("project_id")}, {"action", std::move(action)},
        {"trigger", {{"event", std::string(event)}, {"revision", revision}, {"verification", std::move(proof)},
                     {"parameters", std::move(parameters)}, {"projectHash", saved.at("wiki_project_sha256")}}}};
}

Json project_wiki(const fs::path& project, const modules::Catalog& catalog, Json action,
                  std::string_view event, std::uint64_t& revision)
{
    const auto root = fs::absolute(project).lexically_normal();
    const auto send = [](Json payload) {
        auto reply = studio_wiki(std::move(payload));
        if (!reply.at("ok").get<bool>()) {
            const auto& error = reply.at("error");
            throw ValidationError(error.value("code", "E_WIKI_IO"), "", error.value("message", "Project Wiki unavailable"));
        }
        return std::move(reply.at("result"));
    };
    // Revoking a grant must not depend on valid scenes, imported assets or a playable build.
    const bool automatic = action.at("op") == "sync";
    if (action.at("op") == "status" || action.at("op") == "detach" || automatic) {
        const auto manifest = Json::parse(assets::read_file(root / "project.maha.json", 32ull * 1024 * 1024));
        if (!automatic) {
            try { revision = snapshot_project(root).revision; }
            catch (const std::exception&) { /* A broken journal does not invalidate the project identity. */ }
        }
        auto result = send({{"project", path_text(root)}, {"id", manifest.at("project_id")},
            {"action", automatic ? Json{{"op","status"}} : action},
            {"trigger", {{"event",std::string(event)},{"revision",revision}}}});
        if (!automatic || !result.value("automatic",false)) return result;
        action["expected_binding"] = result.at("binding_id");
    }
    auto saved = inspect_project(root, catalog);
    if (automatic && saved.at("revision") != revision)
        throw ValidationError("E_STALE_REVISION", "", "Game changed before the Wiki update");
    revision = saved.at("revision").get<std::uint64_t>();
    const auto manifest = assets::read_file(root / "project.maha.json", 32ull * 1024 * 1024);
    if (saved.at("history").at("entries").back().at("project_sha256") != modules::sha256(Json::parse(manifest).dump(2) + '\n'))
        throw ValidationError("E_STALE_REVISION", "", "Project changed after inspection");
    saved["wiki_project_sha256"] = modules::sha256(manifest);
    return send(wiki_request(root, saved, std::move(action), event));
}

void record_game_change(const fs::path& project, const modules::Catalog& catalog, Json& committed, std::string_view event)
{
    // Documentation errors must never invalidate an already committed game transaction.
    try {
        std::array<wchar_t, 32768> buffer{};
        const auto environment = [&](const wchar_t* key) -> fs::path {
            const auto length = GetEnvironmentVariableW(key, buffer.data(), static_cast<DWORD>(buffer.size()));
            return length && length < buffer.size() ? fs::path(buffer.data()) : fs::path{};
        };
        if (environment(L"MAHA_AGENT_TRANSACTION") == L"1") return;
        auto home = environment(L"MAHA_WIKI_HOME");
        if (home.empty()) home = environment(L"LOCALAPPDATA") / L"MachEngine/Studio/Wiki";
        if (!home.is_absolute() || !fs::is_directory(home)) return;
        auto revision = committed.at("revision").get<std::uint64_t>();
        auto result = project_wiki(project, catalog, {{"op","sync"}}, event, revision);
        if (result.value("connected", false))
            committed["wiki"] = {{"automatic",result.at("automatic")},{"writes",result.at("writes")}};
    } catch (const ValidationError& error) {
        committed["wiki"] = {{"warning",error.code}};
    } catch (...) {
        committed["wiki"] = {{"warning","E_WIKI_IO"}};
    }
}

Json studio_wiki(Json request)
{
    auto& trigger = request.at("trigger");
    const auto& op = request.at("action").at("op");
    if (trigger.contains("verification") && (op == "sync" || op == "manual" ||
        ((op == "attach" || op == "settings") && trigger.at("verification").is_object()))) {
        // Assets and the source scene can change outside Studio without a new project revision.
        auto& proof = trigger.at("verification");
        try {
            const auto root = fs::u8path(request.at("project").get<std::string>());
            proof = nullptr;
            if (fs::is_regular_file(root / ".maha" / "build.json")) {
                // Wiki jobs run alongside Play. Never contend for the writer lease or recover a
                // transaction here. The worker checks the revision, hash and journal again before publishing.
                const auto manifest = assets::read_file(root / "project.maha.json", 32ull * 1024 * 1024);
                if (fs::exists(root / ".maha" / "pending.json") || trigger.at("projectHash") != modules::sha256(manifest))
                    throw ValidationError("E_WIKI_STALE", "", "Project changed before Wiki verification");
                const ProjectSnapshot active{Json::parse(manifest), trigger.at("revision").get<std::uint64_t>()};
                Json checked = Json::object();
                if (native_game(active.document)) {
                    validate_action_candidate(root, active.document);
                    const auto lock = modules::resolve(modules::load_catalog(source_root / "modules"), active.document);
                    checked = inspect_game(root, active, lock).verification;
                } else {
                    const auto player = cached_player(root);
                    if (fs::is_regular_file(player.directory / "verification.json")) {
                        std::string inputs;
                        validate_action_candidate(root, active.document, &inputs);
                        checked = read_verification(root, player, active, inputs);
                    }
                }
                if (checked.value("verified",false) && checked.at("revision") == trigger.at("revision")
                    && checked.at("project_id") == request.at("id")) proof = std::move(checked);
            }
        } catch (const std::exception&) {
            proof = nullptr;
        }
    }
    const auto node = fs::u8path(MAHA_NODE_COMMAND);
    const auto script = source_root / "tools" / "studio-agent" / "wiki-worker.ts";
    if (!node.is_absolute() || !fs::is_regular_file(node) || !fs::is_regular_file(script))
        throw ValidationError("E_ENV", "", "프로젝트 Wiki에는 Node.js 24 이상과 Wiki 제작 도구가 필요합니다.");
    const AgentFiles files;
    const auto output = files.directory / "reply.json";
    const auto input = request.dump();
    const auto status = run_process(node, {script.native()}, source_root, output, {}, input, 10'000);
    const auto reply = Json::parse(read_all(output), nullptr, false);
    if (!reply.is_object() || !reply.contains("ok") || reply.at("ok") != (status == 0) ||
        !reply.contains(status == 0 ? "result" : "error") || !reply.at(status == 0 ? "result" : "error").is_object())
        throw ValidationError("E_WIKI_PROTOCOL", "", "Wiki 응답을 읽을 수 없습니다. Node.js 버전을 확인하세요.");
    return reply;
}

Json ask_studio(std::string_view pipe, std::string_view prompt, std::uint64_t revision,
                std::string_view context, std::stop_token stop, std::string_view model, std::string_view effort,
                const std::filesystem::path& image)
{
    const auto node = fs::u8path(MAHA_NODE_COMMAND);
    if (!node.is_absolute() || !fs::is_regular_file(node))
        throw ValidationError("E_ENV", "node.exe", "Node.js LTS is required by the development AgentHost");
    if (prompt.empty() || prompt.size() > 16384)
        throw ValidationError("E_ARGUMENT", "", "Enter a short request");
    const AgentFiles files;
    const auto output = files.directory / "reply.json";
    const auto script = source_root / "tools" / "studio-agent" / "cli.ts";
    std::vector<std::wstring> args{script.native(), L"--pipe", fs::u8path(pipe).native(), L"ask",
        L"--revision", std::to_wstring(revision), L"--context", fs::u8path(context).native()};
    if (!model.empty()) args.insert(args.end(), {L"--model", fs::u8path(model).native()});
    if (!image.empty()) args.insert(args.end(), {L"--image", image.native()});
    if (!effort.empty()) args.insert(args.end(), {L"--effort", fs::u8path(effort).native()});
    const auto status = run_process(node, args, source_root, output, {}, prompt, 180'000, nullptr, stop);
    const auto reply = Json::parse(read_all(output), nullptr, false);
    if (!reply.is_object() || !reply.contains("ok") || reply.at("ok") != (status == 0) ||
        !reply.contains(status == 0 ? "result" : "error"))
        throw ValidationError("E_PROTOCOL", "", "Unexpected response from Studio AgentHost");
    return reply;
}

Json produce_assets(const fs::path& python, const fs::path& cook, const Json& gameplay, const fs::path& project, const fs::path& job,
                   const Json& request, std::stop_token stop, const std::function<void(std::string)>& status)
{
    const auto script = source_root / "tools" / "creative" / "worker.py";
    if (!fs::is_regular_file(script) || !fs::is_regular_file(cook) || !fs::is_regular_file(python))
        throw ValidationError("E_CREATION_TOOLS", "", "Check MachAI Python, tools/creative and assetcook.exe");
    if (!gameplay.is_null()) {
        status("게임 로직 타입과 입력에 따른 동작 검증 중");
        const auto probe = cook.parent_path() / "MachGameplayCheck.exe";
        const auto output = job / "script.json";
        const auto text = gameplay.dump();
        const auto result = run_process(probe, {}, source_root, output, {}, text, 30'000, nullptr, stop);
        if (result == 1) {
            const auto issue = Json::parse(assets::read_file(output, 128 * 1024));
            throw ValidationError(issue.at("code"), "/settings/combat/gameplay", issue.at("message"));
        }
        if (result) throw ValidationError("E_SCRIPT_API", "", "게임 로직 사전 검사를 완료하지 못했습니다.");
    }
    const auto report = job / "result.json";
    const auto pulse = [&] {
        const auto path = job / "progress.json";
        try {
            if (assets::ordinary_path(path, false))
                status(Json::parse(assets::read_file(path, 2048)).at("message").get<std::string>());
        } catch (const std::exception&) {
            // A progress file can be replaced between polls. Only the final report is authoritative.
        }
    };
    const auto input = request.dump();
    const auto code = run_process(python, {L"-I", L"-X", L"utf8", script.native(), L"--project", project.native(),
        L"--assetcook", cook.native(), L"--output", job.native()}, source_root, job / "worker.log", {}, input,
        7'200'000, nullptr, stop, pulse);
    if (!assets::ordinary_path(report, false))
        throw ValidationError("E_CREATION_TOOLS", "", "Check the MachAI Python environment and tools/creative");
    const auto reply = Json::parse(assets::read_file(report, 128 * 1024));
    if (code != 0 || reply.at("ok") != true)
        throw ValidationError("E_CREATION", "", reply.value("error", "Asset production failed"));
    return reply.at("result");
}

Json ask_player(const fs::path& project, std::wstring_view prompt, std::string_view request_id,
                bool software_dx12, std::wstring_view expected_revision)
{
    if (prompt.empty() || prompt.size() > 4096) {
        throw ValidationError("E_ARGUMENT", "", "Expected a change request of at most 4096 characters");
    }
    if (request_id.empty() || request_id.size() > 100 || !std::ranges::all_of(request_id, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.';
    })) {
        throw ValidationError("E_REQUEST_ID", "--request-id", "Expected 1 to 100 letters, digits, dots, dashes or underscores");
    }
    const auto node = fs::u8path(MAHA_NODE_COMMAND);
    if (!node.is_absolute() || !fs::is_regular_file(node)) {
        throw ValidationError("E_ENV", "node.exe", "Node.js LTS is required by the development AgentHost");
    }
    const auto root = fs::absolute(project);
    const auto active = snapshot_project(root);
    const auto& profile = active.document.at("preset").at("id").get_ref<const std::string&>();
    const bool action = modules::is_action_profile(profile);
    if (!action && profile != "foundation.primitive") {
        throw ValidationError("E_UNSUPPORTED", "", "AgentHost requires a primitive or action project");
    }
    if (software_dx12 && !action) {
        throw ValidationError("E_ARGUMENT", "--software-dx12", "An action profile is required");
    }

    const AgentFiles files;
    const auto output = files.directory / "reply.json";
    const auto journal = root / ".maha" / "ask" / modules::sha256(request_id) / "journal.json";
    const auto failure_path = [&] {
        return fs::is_regular_file(journal) ? journal : fs::path{};
    };
    std::array<wchar_t, 32768> executable{};
    const DWORD size = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (size == 0 || size >= executable.size()) {
        throw ValidationError("E_PROCESS", "", "Cannot resolve the CLI executable path");
    }

    const auto script = source_root / "tools" / "agent" / "index.ts";
    const auto prompt_bytes = fs::path(prompt).u8string();
    const std::string_view input(reinterpret_cast<const char*>(prompt_bytes.data()), prompt_bytes.size());
    DWORD status{};
    try {
        std::vector<std::wstring> arguments{script.native(), L"--cli", executable.data(), L"--project", root.native(),
            L"--request-id", fs::u8path(request_id).native(), L"--cancel-file", (files.directory / "cancel").native()};
        if (software_dx12) arguments.push_back(L"--software-dx12");
        if (!expected_revision.empty()) {
            arguments.push_back(L"--expected-revision");
            arguments.emplace_back(expected_revision);
        }
        status = run_process(node, arguments, root, output, {}, input, action ? 960'000 : 180'000);
    } catch (const ValidationError& error) {
        throw ValidationError(error.code, path_text(failure_path()), error.what());
    }
    constexpr std::uintmax_t reply_limit = 1024 * 1024;
    if (fs::file_size(output) > reply_limit) {
        throw ValidationError("E_AGENT", path_text(failure_path()), "AgentHost response exceeded its size limit");
    }
    auto reply = Json::parse(read_all(output), nullptr, false);
    if (reply.is_object() && status == 0 && reply["status"] == "succeeded" &&
        reply["request_id"].is_string() && reply["request_id"].get_ref<const std::string&>() == request_id &&
        reply["revision"].is_number_unsigned()) {
        reply["journal"] = path_text(journal);
        return reply;
    }
    if (reply.is_object() && status != 0 && reply["status"] == "failed") {
        reject_agent(reply, failure_path());
    }
    throw ValidationError("E_AGENT", path_text(failure_path()), "AgentHost did not return a valid result");
}

}
