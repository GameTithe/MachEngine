#include "engine/commands/launch.hpp"

#include "engine/commands/journal.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/world/world.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <vector>

namespace maha::commands {
namespace {

namespace fs = std::filesystem;
using modules::Json;
using modules::ValidationError;

const fs::path source_root = fs::u8path(MAHA_SOURCE_ROOT);
const fs::path cmake_exe = fs::u8path(MAHA_CMAKE_COMMAND);

struct CloseHandleDeleter {
    void operator()(void* value) const { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
using NativeHandle = std::unique_ptr<void, CloseHandleDeleter>;

std::string path_text(const fs::path& path)
{
    const auto text = path.generic_u8string();
    return {text.begin(), text.end()};
}

std::string read_all(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) throw ValidationError("E_IO", path_text(path), "Cannot read file");
    return {std::istreambuf_iterator<char>(input), {}};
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

DWORD run_process(const fs::path& executable, const std::vector<std::wstring>& arguments,
                  const fs::path& working, const fs::path& log, const fs::path& error_log,
                  bool provider_credentials = false)
{
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    NativeHandle output(CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
    NativeHandle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    NativeHandle error_output;
    if (!error_log.empty()) {
        error_output.reset(CreateFileW(error_log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    }
    if (output.get() == INVALID_HANDLE_VALUE || input.get() == INVALID_HANDLE_VALUE
        || error_output.get() == INVALID_HANDLE_VALUE) {
        throw ValidationError("E_IO", path_text(log), "Cannot open process redirection");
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
    std::array<HANDLE, 3> handles{input.get(), output.get(), error_output.get()};
    const auto count = error_output ? 3 : 2;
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
    NativeHandle job;
    DWORD creation = CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
    if (provider_credentials) {
        job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            throw ValidationError("E_PROCESS", "", "Cannot bind AgentHost lifetime to the CLI");
        }
        creation |= CREATE_SUSPENDED;
    }
    std::wstring environment;
    if (!provider_credentials) {
        const std::unique_ptr<wchar_t, decltype(&FreeEnvironmentStringsW)>
            inherited(GetEnvironmentStringsW(), &FreeEnvironmentStringsW);
        if (!inherited) throw ValidationError("E_PROCESS", "", "Cannot read child environment");
        for (const auto* item = inherited.get(); *item;) {
            const std::wstring_view entry(item);
            const auto key = entry.substr(0, entry.find(L'=', 1));
            const auto is_credential = [&](const wchar_t* name) {
                return CompareStringOrdinal(key.data(), static_cast<int>(key.size()), name, -1, TRUE) == CSTR_EQUAL;
            };
            if (!is_credential(L"OPENAI_API_KEY") && !is_credential(L"MAHA_OPENAI_API_KEY")) {
                environment.append(entry);
                environment.push_back(L'\0');
            }
            item += entry.size() + 1;
        }
        if (environment.empty()) environment.push_back(L'\0');
        environment.push_back(L'\0');
    }
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE, creation,
                        provider_credentials ? nullptr : environment.data(),
                        working.c_str(), &startup.StartupInfo, &process)) {
        throw ValidationError("E_PROCESS", path_text(executable),
                              "Cannot start process, Win32 error " + std::to_string(GetLastError()));
    }
    NativeHandle handle(process.hProcess);
    NativeHandle thread(process.hThread);
    if (job && (!AssignProcessToJobObject(job.get(), handle.get()) || ResumeThread(thread.get()) == DWORD(-1))) {
        TerminateProcess(handle.get(), 1);
        throw ValidationError("E_PROCESS", "", "Cannot start isolated AgentHost process");
    }
    DWORD exit_code{};
    if (WaitForSingleObject(handle.get(), INFINITE) != WAIT_OBJECT_0
        || !GetExitCodeProcess(handle.get(), &exit_code)) {
        throw ValidationError("E_PROCESS", path_text(executable), "Cannot wait for child exit");
    }
    return exit_code;
}

void require_success(const fs::path& executable, const std::vector<std::wstring>& arguments,
                     const fs::path& working, const fs::path& log, const fs::path& error_log = {})
{
    const auto code = run_process(executable, arguments, working, log, error_log);
    if (code != 0) {
        throw ValidationError("E_PROCESS", path_text(error_log.empty() ? log : error_log),
                              "Child process failed with exit code " + std::to_string(code));
    }
}

std::string build_configuration(std::string_view configuration)
{
    if (configuration == "development" || configuration == "tests") return "Debug";
    if (configuration == "shipping") return "Release";
    throw ValidationError("E_ARGUMENT", "--configuration", "Expected development, tests or shipping");
}

fs::path artifact_path(const fs::path& build_dir, std::string_view configuration)
{
    return build_dir / "artifacts" / build_configuration(configuration) / "maha_foundation_player.exe";
}

bool primitive(const Json& project) { return project.at("preset").at("id") == "foundation.primitive"; }

fs::path startup_scene(const fs::path& root)
{
    const auto local = root / "primitive.scene.json";
    return fs::exists(local) ? fs::absolute(local) :
        source_root / "tests" / "fixtures" / "foundation" / "primitive.scene.json";
}

Json session_request(const fs::path& root, const Json& document, std::uint64_t revision,
                     const RunOptions& options)
{
    const auto& settings = document.at("settings");
    const auto speed = settings.value("movement_speed", 1.0);
    if (speed < 0.01 || speed > 32 || !std::isfinite(speed) || options.ticks > 36000) {
        throw ValidationError("E_SETTINGS", "/settings/movement_speed", "Invalid movement speed or tick count");
    }
    auto request = Json{{"scene", path_text(startup_scene(root))}, {"movement_speed", speed},
        {"revision", revision}, {"ticks", options.ticks}, {"headless", options.headless},
        {"gpu_debug", options.gpu_debug}};
    if (!options.capture.empty()) request["capture"] = path_text(fs::absolute(options.capture));
    return request;
}

struct VerifiedPlayer {
    Json receipt;
    Json lock;
    fs::path directory;
    fs::path artifact;
};

VerifiedPlayer cached_player(const fs::path& root)
{
    const auto receipt_path = root / ".maha" / "build.json";
    auto receipt = Json::parse(read_all(receipt_path));
    const auto id = receipt.at("build_id").get<std::string>();
    const auto parsed = kernel::Uuid::parse(id);
    if (!parsed || parsed->str() != id) {
        throw ValidationError("E_BUILD_STALE", path_text(receipt_path), "Invalid build ID");
    }
    const auto build = source_root / "out" / "player-build" / id;
    const auto binary = artifact_path(build, receipt.at("configuration").get<std::string>());
    auto lock = modules::read_document(build / "selected.lock.json", modules::DocumentKind::lock);
    if (modules::sha256(read_all(binary)) != receipt.at("artifact_sha256").get<std::string>() ||
        modules::sha256(lock.dump()) != receipt.at("lock_sha256").get<std::string>()) {
        throw ValidationError("E_BUILD_STALE", path_text(build), "Build artifact or source lock changed");
    }
    return {std::move(receipt), std::move(lock), build, binary};
}

bool matching_selected_modules(const Json& old_lock, const Json& new_lock)
{
    for (const auto key : {"project_profile", "engine_api", "target", "activation_order", "modules", "bindings"}) {
        if (old_lock.at(key) != new_lock.at(key)) return false;
    }
    return true;
}

void verify_scene(const Json& request)
{
    const auto scene = world::AuthoringWorld::load(fs::u8path(request.at("scene").get<std::string>()));
    if (!scene) throw ValidationError(scene.error().code, scene.error().path, scene.error().message);
}

}

Json build_player(const fs::path& project, const modules::Catalog& catalog, std::string_view configuration)
{
    const auto mode = build_configuration(configuration);
    const auto active = snapshot_project(project);
    const auto revision = active.revision;
    const auto lock = modules::resolve(catalog, active.document);
    for (const auto& module : lock.at("modules")) {
        const auto id = module.at("id").get<std::string>();
        if (module.at("kind") != "native") {
            throw ValidationError("E_UNSUPPORTED", id, "The Foundation Player currently executes native modules");
        }
        if (!fs::equivalent(catalog.packages.at(id).root, source_root / "modules" / fs::u8path(id))) {
            throw ValidationError("E_MODULE_SOURCE", id, "Native package source must be in the MachEngine source tree");
        }
    }
    const auto root = fs::absolute(project);
    if (primitive(active.document)) verify_scene(session_request(root, active.document, revision, {}));
    const auto id = kernel::Uuid::generate().str();
    const auto build_dir = source_root / "out" / "player-build" / id;
    fs::create_directories(build_dir);
    const auto selected_lock = build_dir / "selected.lock.json";
    modules::write_lock(selected_lock, lock);

    const auto suffix = configuration == "tests" ? "build-test" : configuration;
    const auto preset = fs::u8path("windows-" + std::string(suffix)).native();
    std::cerr << "Configuring and building Win32 Player\n";
    require_success(cmake_exe, {L"--preset", preset, L"-B", build_dir.native(),
        L"-DBUILD_TESTING=OFF", L"-DMAHA_PLAYER_LOCK=" + selected_lock.native()},
        source_root, build_dir / "configure.log");
    require_success(cmake_exe, {L"--build", build_dir.native(), L"--config", fs::path(mode).native(), L"--parallel", L"6",
        L"--target", L"maha_foundation_player"}, source_root, build_dir / "build.log");

    const auto artifact = artifact_path(build_dir, configuration);
    const auto artifact_hash = modules::sha256(read_all(artifact));
    auto build_lock = lock;
    build_lock["status"] = "built";
    build_lock["engine_build_id"] = artifact_hash;
    const auto toolchain = read_all(source_root / "toolchain.lock.json");
    build_lock["toolchain_lock_hash"] = modules::sha256(toolchain);
    for (auto& module : build_lock.at("modules")) {
        if (module.at("id") == "maha.script.luau") {
            build_lock["luau_revision"] = Json::parse(toolchain).at("luau").at("revision");
        }
        module["native_build_id"] = artifact_hash;
    }
    const auto built_lock_file = build_dir / "built.lock.json";
    modules::write_lock(built_lock_file, build_lock);

    const auto selection_hash = modules::sha256(lock.dump());
    Json receipt = {
        {"artifact", path_text(artifact)}, {"artifact_sha256", artifact_hash}, {"engine_build_id", artifact_hash},
        {"build_id", id}, {"configuration", configuration}, {"lock_sha256", selection_hash}, {"revision", revision},
        {"configure_log", path_text(build_dir / "configure.log")}, {"build_log", path_text(build_dir / "build.log")},
        {"build_lock", path_text(built_lock_file)}, {"built_lock_sha256", modules::sha256(read_all(built_lock_file))},
        {"toolchain_lock_hash", build_lock.at("toolchain_lock_hash")}
    };
    if (primitive(active.document)) {
        receipt.update(Json::parse(read_all(build_dir / "player-source.json")));
    }
    publish_build_receipt(root, catalog, selection_hash, receipt);
    return receipt;
}

Json run_player(const fs::path& project, const modules::Catalog& catalog, const RunOptions& options)
{
    const auto root = fs::absolute(project);
    const auto active = snapshot_project(project);
    const auto revision = active.revision;
    const auto active_lock = modules::resolve(catalog, active.document);
    const auto player = cached_player(root);
    const bool exact = player.receipt.at("revision").get<std::uint64_t>() == revision && player.lock == active_lock;
    if (!exact && (!options.reuse_native || !matching_selected_modules(player.lock, active_lock))) {
        throw ValidationError("E_BUILD_STALE", path_text(root), "Project or selected package content changed");
    }
    auto document = active.document;
    if (!options.candidate.empty()) {
        auto proposed = modules::read_document(options.candidate, modules::DocumentKind::project);
        if (proposed.at("project_id") != document.at("project_id")
            || !matching_selected_modules(active_lock, modules::resolve(catalog, proposed))) {
            throw ValidationError("E_CANDIDATE", path_text(options.candidate), "Candidate requires a different native Player");
        }
        document = std::move(proposed);
    }
    const auto run_id = kernel::Uuid::generate().str();
    const auto& build_dir = player.directory;
    std::vector<std::wstring> arguments{(build_dir / "selected.lock.json").native()};
    if (primitive(document)) {
        const auto request = session_request(root, document, revision, options);
        verify_scene(request);
        const auto specification = build_dir / ("session-" + run_id + ".json");
        modules::replace_file_atomically(specification, request.dump() + "\n");
        arguments.push_back(specification.native());
    }
    const auto log = build_dir / ("run-" + run_id + ".json");
    const auto error_log = build_dir / ("run-" + run_id + ".log");
    std::cerr << "Running the selected Win32 Player\n";
    require_success(player.artifact, arguments, root, log, error_log);
    auto result = Json::parse(read_all(log));
    if (result.contains("api_declarations")) {
        const auto declarations = build_dir / ("api-" + run_id + ".d.luau");
        const auto metadata = build_dir / ("api-" + run_id + ".json");
        modules::replace_file_atomically(declarations, result.at("api_declarations").get<std::string>());
        modules::replace_file_atomically(metadata, result.at("api").dump(2) + "\n");
        result.erase("api_declarations");
        result["api_files"] = {{"metadata", path_text(metadata)}, {"types", path_text(declarations)}};
    }
    result["run_log"] = path_text(log);
    result["run_diagnostics"] = path_text(error_log);
    result["revision"] = revision;
    result["build_id"] = player.receipt.at("build_id");
    result["engine_build_id"] = player.receipt.at("engine_build_id");
    for (const auto key : {"source_revision", "source_dirty", "toolchain_lock_hash"}) {
        if (player.receipt.contains(key)) result[key] = player.receipt.at(key);
    }
    result["lock_sha256"] = modules::sha256(active_lock.dump());
    return result;
}

Json package_player(const fs::path& project, const modules::Catalog& catalog, const fs::path& output)
{
    const auto root = fs::absolute(project);
    const auto active = snapshot_project(root);
    if (!primitive(active.document)) throw ValidationError("E_PACKAGE", "", "Expected the primitive preset");
    const auto lock = modules::resolve(catalog, active.document);
    const auto player = cached_player(root);
    if (lock != player.lock || active.revision != player.receipt.at("revision").get<std::uint64_t>()
        || player.receipt.at("configuration") != "shipping") {
        throw ValidationError("E_PACKAGE", "", "Build the current project with the shipping configuration");
    }
    auto request = session_request(root, active.document, active.revision, {});
    verify_scene(request);
    const auto scene = fs::u8path(request.at("scene").get<std::string>());
    request["scene"] = "primitive.scene.json";
    const auto shipped_lock = player.directory / "built.lock.json";
    const auto built_lock = read_all(shipped_lock);
    if (modules::sha256(built_lock) != player.receipt.value("built_lock_sha256", std::string{})) {
        throw ValidationError("E_BUILD_STALE", path_text(shipped_lock), "Build lock changed or has no build receipt");
    }
    Json provenance;
    for (const auto key : {"build_id", "engine_build_id", "artifact_sha256", "toolchain_lock_hash",
                           "built_lock_sha256", "source_revision", "source_dirty"}) {
        provenance[key] = player.receipt.at(key);
    }
    const auto destination = fs::absolute(output);
    const auto staging = destination.parent_path() / (".maha-package-" + kernel::Uuid::generate().str());
    if (!fs::create_directory(staging)) throw ValidationError("E_PACKAGE", path_text(staging), "Cannot stage package");
    try {
        fs::copy_file(player.artifact, staging / "MachEngine.exe");
        fs::copy_file(scene, staging / "primitive.scene.json");
        modules::replace_file_atomically(staging / "modules.lock.json", built_lock);
        modules::replace_file_atomically(staging / "build.json", provenance.dump(2) + "\n");
        fs::copy_file(player.directory / "_deps" / "luau-src" / "LICENSE.txt", staging / "LICENSE-Luau.txt");
        fs::copy_file(player.directory / "_deps" / "nlohmann_json-src" / "LICENSE.MIT", staging / "LICENSE-nlohmann-json.txt");
        modules::replace_file_atomically(staging / "session.json", request.dump(2) + "\n");
        modules::publish_path_no_replace(staging, destination);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
    return Json{{"package", path_text(destination)}, {"build_id", player.receipt.at("build_id")},
                {"revision", active.revision}};
}

Json ask_player(const fs::path& project, std::wstring_view prompt, std::wstring_view request_id)
{
    const auto root = fs::absolute(project);
    snapshot_project(root);
    const auto attempt = root / ".maha" / "ask-process" / kernel::Uuid::generate().str();
    fs::create_directories(attempt);
    const auto out = attempt / "reply.json";
    const auto errors = attempt / "process.log";
    wchar_t executable[32768]{};
    if (!GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)))) {
        throw ValidationError("E_PROCESS", "", "Cannot resolve the CLI executable path");
    }
    const auto node = fs::u8path(MAHA_NODE_COMMAND);
    if (!node.is_absolute() || !fs::is_regular_file(node)) {
        throw ValidationError("E_ENV", "node.exe", "Node.js LTS is required by the development AgentHost");
    }
    const auto id = request_id.empty() ? fs::u8path(kernel::Uuid::generate().str()).native() : std::wstring(request_id);
    const auto entry = source_root / "tools" / "agent" / "index.ts";
    const auto status = run_process(node, {entry.native(), L"--cli", executable, L"--project", root.native(),
        L"--request-id", id, L"--prompt", std::wstring(prompt)}, root, out, errors, true);
    auto reply = Json::parse(read_all(out), nullptr, false);
    if (reply.is_discarded() || !reply.is_object()) {
        throw ValidationError("E_AGENT", path_text(errors), "AgentHost process exited with " + std::to_string(status));
    }
    if (status != 0) {
        throw ValidationError(reply.value("code", "E_AGENT"), reply.value("journal", path_text(out)),
                              reply.value("message", "AgentHost failed"));
    }
    return reply;
}

}
