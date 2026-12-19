#include "engine/modules/catalog.hpp"
#include "engine/modules/module_host.hpp"
#include "engine/modules/player_profile.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#ifdef MAHA_PLAYER_HAS_LUAU
#include "engine/script/api_registry.hpp"
#endif

#ifdef MAHA_PRIMITIVE_PLAYER
#include "apps/player/primitive_session.hpp"

#include <fstream>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <utility>

namespace {

std::filesystem::path executable_directory()
{
    std::array<wchar_t, 32768> path{};
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (size == 0 || size >= path.size()) throw std::runtime_error("Cannot locate the Player executable");
    return std::filesystem::path(std::wstring_view(path.data(), size)).parent_path();
}

}

int wmain(int argc, wchar_t** argv)
try {
#ifdef MAHA_PRIMITIVE_PLAYER
    const auto startup = std::chrono::steady_clock::now();
#endif
    using namespace maha::modules;
    namespace fs = std::filesystem;
    void* studio_channel{};
#if defined(MAHA_DEVELOPMENT_OVERLAY) && defined(MAHA_PLAYER_HAS_ARENA)
    if (argc == 4) {
        // An inherited mapping is a capability. A project or session file cannot opt into embedding.
        const std::wstring_view value(argv[3]);
        if (value.empty() || value.size() > 20 || value.find_first_not_of(L"0123456789") != value.npos) {
            throw std::invalid_argument("Invalid Studio channel");
        }
        studio_channel = reinterpret_cast<void*>(static_cast<std::uintptr_t>(std::stoull(argv[3])));
        if (!studio_channel || studio_channel == INVALID_HANDLE_VALUE) throw std::invalid_argument("Invalid Studio channel");
    }
#endif
    if (argc < 1 || (argc > 3 && !studio_channel)) {
        throw std::invalid_argument("Expected a resolved module lock and optional session request");
    }
    const auto package_root = argc == 1 ? executable_directory() : fs::path{};
    const auto lock = read_document(argc == 1 ? package_root / "modules.lock.json" : fs::path(argv[1]),
                                    DocumentKind::lock);
    const auto& profile = lock.at("project_profile").get_ref<const std::string&>();
    const bool scene = is_scene_profile(profile);
    if (!scene && argc >= 3) throw std::invalid_argument("A scene profile is required for a session request");
#if defined(MAHA_DEVELOPMENT_OVERLAY) && defined(MAHA_PLAYER_HAS_ARENA)
    if (studio_channel && !is_action_profile(profile)) throw std::invalid_argument("Expected an action project");
#endif
    if (argc == 1 && (!scene || lock.at("status") != "built")) {
        throw std::invalid_argument("Default launch requires a built scene package");
    }
    if (is_action_profile(profile) && argc == 2) throw std::invalid_argument("An action profile requires a session request");
    const auto modules = lock.at("activation_order").get<std::vector<std::string>>();
    const auto registered = linked_modules();
    ModuleHost host{registered};
    const bool started = host.start(modules);
    constexpr std::string_view luau_module = "maha.script.luau";
    constexpr std::string_view physics_module = "maha.physics.jolt";
    constexpr std::string_view movement_module = "maha.move.character";
    const bool has_luau = std::ranges::find(modules, luau_module) != modules.end();
    const bool has_physics = std::ranges::find(modules, physics_module) != modules.end();
    const bool has_movement = std::ranges::find(modules, movement_module) != modules.end();
    const bool physics_ready = !has_physics || (started && host.invoke(host.owner_of(physics_module), "physics.query"));
    const bool movement_ready = !has_movement || (started && host.invoke(host.owner_of(movement_module), "movement.intent"));
    const bool inspected = started && physics_ready && movement_ready && (has_luau
        ? host.invoke(host.owner_of(luau_module), "script.runtime")
        : (has_physics || has_movement || host.invoke("foundation.lifecycle")));

    Json result = Json::object();
    if (started && scene) {
#ifdef MAHA_PRIMITIVE_PLAYER
        if (!has_luau || !inspected ||
            !host.invoke(host.owner_of("maha.render.core"), "render.submission") ||
            !host.invoke(host.owner_of("maha.render.dx12"), "gpu.device")) {
            throw std::runtime_error("The primitive session requires active Luau and DX12 modules");
        }
        const auto request_file = argc >= 3 ? fs::absolute(argv[2])
            : (argc == 1 ? package_root : executable_directory()) / "session.json";
        std::ifstream input(request_file, std::ios::binary);
        if (!input) throw std::runtime_error("Missing primitive session request");
        result = maha::runtime::run_primitive(Json::parse(input), request_file.parent_path(), modules,
                                              lock.at("bindings"), host, startup, studio_channel);
#else
        throw std::runtime_error("The selected Player does not include the primitive session");
#endif
    }
    if (started && has_luau) {
#ifdef MAHA_PLAYER_HAS_LUAU
        if (!inspected) throw std::runtime_error("Selected Luau service could not be invoked");
        auto surface = maha::script::build_api_surface(modules);
        if (!surface) {
            const auto& error = surface.error();
            throw std::runtime_error(error.code + " " + error.path + ": " + error.message);
        }
        result["api"] = std::move(surface->metadata);
        result["api_sha256"] = std::move(surface->sha256);
        result["api_declarations"] = std::move(surface->declarations);
#else
        throw std::runtime_error("The selected Player cannot export the Luau API");
#endif
    }
    host.stop();
    auto events = Json::array();
    for (const auto& entry : host.trace()) {
        events.push_back({{"module", entry.module}, {"event", lifecycle_name(entry.event)}, {"detail", entry.detail}});
    }
    result["activation_order"] = modules;
    auto registered_ids = Json::array();
    for (const auto& module : registered) registered_ids.push_back(module.id);
    result["registered_modules"] = std::move(registered_ids);
    result["service_invoked"] = inspected;
    result["lifecycle"] = std::move(events);
    std::cout << result.dump() << '\n';
    return started ? 0 : 1;
}
catch (const maha::modules::ValidationError& error) {
    if (error.code.starts_with("E_SCRIPT_") || error.code.starts_with("E_COMBAT_")) {
        const maha::modules::Json diagnostic{{"code",error.code},{"location",error.location},{"message",error.what()}};
        std::cerr << diagnostic.dump(-1, ' ', false, maha::modules::Json::error_handler_t::replace) << '\n';
    } else {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
