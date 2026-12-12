#include "engine/modules/catalog.hpp"
#include "engine/modules/module_host.hpp"

#ifdef MAHA_PRIMITIVE_PLAYER
#include "apps/player/primitive_session.hpp"
#endif

#include <fstream>
#include <iostream>

int wmain(int argc, wchar_t** argv)
try {
    using namespace maha::modules;
    namespace fs = std::filesystem;
    if (argc > 3) throw std::invalid_argument("Expected a module lock and an optional session request");
    const auto executable = fs::absolute(argv[0]);
    const auto lock_file = argc > 1 ? fs::path(argv[1]) : executable.parent_path() / "modules.lock.json";
    const auto lock = read_document(lock_file, DocumentKind::lock);
    const auto modules = lock.at("activation_order").get<std::vector<std::string>>();
    ModuleHost host{linked_modules()};
    const bool started = host.start(modules);
    const bool inspected = started && host.invoke("foundation.lifecycle");
    Json result = Json::object();
    if (started && lock.at("project_profile") == "foundation.primitive") {
#ifdef MAHA_PRIMITIVE_PLAYER
        const auto request_file = argc == 3 ? fs::path(argv[2]) : executable.parent_path() / "session.json";
        std::ifstream input(request_file, std::ios::binary);
        if (!input) throw std::runtime_error("Missing primitive session request");
        const auto request = Json::parse(input);
        result = maha::runtime::run_primitive(request, fs::absolute(request_file).parent_path(), modules);
#else
        throw std::runtime_error("The selected build does not contain the primitive session");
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
