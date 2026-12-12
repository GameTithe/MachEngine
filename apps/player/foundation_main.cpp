#include "engine/modules/catalog.hpp"
#include "engine/modules/module_host.hpp"

#ifdef MAHA_PLAYER_HAS_LUAU
#include "engine/script/api_registry.hpp"
#endif

#ifdef MAHA_PRIMITIVE_PLAYER
#include "apps/player/primitive_session.hpp"

#include <fstream>
#endif

#include <algorithm>
#include <iostream>
#include <string_view>
#include <utility>

int wmain(int argc, wchar_t** argv)
try {
    using namespace maha::modules;
    if (argc < 2 || argc > 3) throw std::invalid_argument("Expected a resolved module lock and optional session request");
    const auto lock = read_document(argv[1], DocumentKind::lock);
    const bool primitive = lock.at("project_profile") == "foundation.primitive";
    if (!primitive && argc == 3) throw std::invalid_argument("Only foundation.primitive takes a session request");
    const auto modules = lock.at("activation_order").get<std::vector<std::string>>();
    ModuleHost host{linked_modules()};
    const bool started = host.start(modules);
    constexpr std::string_view luau_module = "maha.script.luau";
    const bool has_luau = std::ranges::find(modules, luau_module) != modules.end();
    const bool inspected = started && (has_luau
        ? host.invoke(host.owner_of(luau_module), "script.runtime")
        : host.invoke("foundation.lifecycle"));

    Json result = Json::object();
    if (started && primitive) {
#ifdef MAHA_PRIMITIVE_PLAYER
        if (!has_luau || !inspected ||
            !host.invoke(host.owner_of("maha.render.core"), "render.submission") ||
            !host.invoke(host.owner_of("maha.render.dx12"), "gpu.device")) {
            throw std::runtime_error("The primitive session requires active Luau and DX12 modules");
        }
        namespace fs = std::filesystem;
        const auto request_file = argc == 3 ? fs::absolute(argv[2])
                                            : fs::absolute(argv[0]).parent_path() / "session.json";
        std::ifstream input(request_file, std::ios::binary);
        if (!input) throw std::runtime_error("Missing primitive session request");
        result = maha::runtime::run_primitive(Json::parse(input), request_file.parent_path(), modules);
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
    result["service_invoked"] = inspected;
    result["lifecycle"] = std::move(events);
    std::cout << result.dump() << '\n';
    return started ? 0 : 1;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
