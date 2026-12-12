#include "engine/commands/launch.hpp"

#include "engine/commands/journal.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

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
#include <system_error>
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
                  const fs::path& working, const fs::path& log, const fs::path& error_log)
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
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                        nullptr, working.c_str(), &startup.StartupInfo, &process)) {
        throw ValidationError("E_PROCESS", path_text(executable),
                              "Cannot start process, Win32 error " + std::to_string(GetLastError()));
    }
    NativeHandle handle(process.hProcess);
    NativeHandle thread(process.hThread);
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

Json primitive_request(const fs::path& root, const ProjectSnapshot& project, const RunOptions& options)
{
    const auto local_scene = root / "primitive.scene.json";
    const auto scene = fs::exists(local_scene) ? local_scene :
        source_root / "tests" / "fixtures" / "foundation" / "primitive.scene.json";
    const auto& settings = project.document.at("settings");
    const auto configured_speed = settings.value("movement_speed", Json(1.0));
    if (!configured_speed.is_number()) {
        throw ValidationError("E_SETTINGS", "/settings/movement_speed", "Expected a number");
    }
    const auto speed = configured_speed.get<double>();
    if (!std::isfinite(speed) || speed < 0.01 || speed > 32.0) {
        throw ValidationError("E_SETTINGS", "/settings/movement_speed", "Expected a number from 0.01 to 32");
    }
    Json request{{"scene", path_text(scene)}, {"revision", project.revision}, {"movement_speed", speed},
                 {"ticks", options.ticks}, {"headless", options.headless}, {"gpu_debug", options.gpu_debug}};
    if (!options.capture.empty()) request["capture"] = path_text(fs::absolute(options.capture));
    return request;
}

}

Json build_player(const fs::path& project, const modules::Catalog& catalog, std::string_view configuration)
{
    const auto mode = build_configuration(configuration);
    std::uint64_t revision{};
    const auto lock = resolve_active_project(project, catalog, false, &revision);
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
    require_success(cmake_exe, {L"--build", build_dir.native(), L"--config", fs::path(mode).native(),
        L"--target", L"maha_foundation_player"}, source_root, build_dir / "build.log");

    const auto artifact = artifact_path(build_dir, configuration);
    const auto artifact_hash = modules::sha256(read_all(artifact));
    auto build_lock = lock;
    build_lock["status"] = "built";
    build_lock["engine_build_id"] = artifact_hash;
    build_lock["toolchain_lock_hash"] = modules::sha256(read_all(source_root / "toolchain.lock.json"));
    for (auto& module : build_lock.at("modules")) {
        if (module.at("kind") == "native") module["native_build_id"] = artifact_hash;
    }
    modules::write_lock(build_dir / "built.lock.json", build_lock);

    const auto selection_hash = modules::sha256(lock.dump());
    Json receipt = {
        {"artifact", path_text(artifact)}, {"artifact_sha256", artifact_hash}, {"engine_build_id", artifact_hash},
        {"build_id", id}, {"configuration", configuration}, {"lock_sha256", selection_hash}, {"revision", revision},
        {"configure_log", path_text(build_dir / "configure.log")}, {"build_log", path_text(build_dir / "build.log")},
        {"build_lock", path_text(build_dir / "built.lock.json")}
    };
    publish_build_receipt(root, catalog, selection_hash, receipt);
    return receipt;
}

Json run_player(const fs::path& project, const modules::Catalog& catalog, const RunOptions& options)
{
    const auto active = snapshot_project(project);
    const auto revision = active.revision;
    const auto lock = modules::resolve(catalog, active.document);
    const auto lock_sha256 = modules::sha256(lock.dump());
    const auto root = fs::absolute(project);
    const auto receipt_path = root / ".maha" / "build.json";
    const auto receipt = Json::parse(read_all(receipt_path));
    if (receipt.at("lock_sha256").get<std::string>() != lock_sha256
        || receipt.at("revision").get<std::uint64_t>() != revision) {
        throw ValidationError("E_BUILD_STALE", path_text(receipt_path), "Project or selected package content changed");
    }
    const auto id = receipt.at("build_id").get<std::string>();
    const auto parsed_id = kernel::Uuid::parse(id);
    if (!parsed_id || parsed_id->str() != id) {
        throw ValidationError("E_BUILD_STALE", path_text(receipt_path), "Invalid build ID");
    }
    const auto build_dir = source_root / "out" / "player-build" / id;
    const auto artifact = artifact_path(build_dir, receipt.at("configuration").get<std::string>());
    const auto selected_lock = build_dir / "selected.lock.json";
    if (modules::sha256(read_all(artifact)) != receipt.at("artifact_sha256").get<std::string>()
        || modules::read_document(selected_lock, modules::DocumentKind::lock) != lock) {
        throw ValidationError("E_BUILD_STALE", path_text(build_dir), "Build artifact or selected lock changed");
    }
    const auto run_id = kernel::Uuid::generate().str();
    std::vector<std::wstring> arguments{selected_lock.native()};
    if (lock.at("project_profile") == "foundation.primitive") {
        const auto request = primitive_request(root, active, options);
        const auto request_path = build_dir / ("session-" + run_id + ".json");
        modules::replace_file_atomically(request_path, request.dump() + '\n');
        arguments.push_back(request_path.native());
    } else if (options.ticks || options.gpu_debug || !options.capture.empty()) {
        throw ValidationError("E_ARGUMENT", "", "Ticks, capture, and GPU debugging require foundation.primitive");
    }
    const auto log = build_dir / ("run-" + run_id + ".json");
    const auto error_log = build_dir / ("run-" + run_id + ".log");
    std::cerr << "Running the selected Win32 Player\n";
    require_success(artifact, arguments, root, log, error_log);
    auto result = Json::parse(read_all(log));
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
    result["revision"] = revision;
    result["build_id"] = id;
    result["engine_build_id"] = receipt.at("engine_build_id");
    result["lock_sha256"] = lock_sha256;
    return result;
}

}
