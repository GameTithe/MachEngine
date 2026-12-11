#include "engine/modules/catalog.hpp"
#include "engine/modules/module_host.hpp"

#include <iostream>

int wmain(int argc, wchar_t** argv)
try {
    using namespace maha::modules;
    if (argc != 2) throw std::invalid_argument("Expected a resolved module lock");
    const auto lock = read_document(argv[1], DocumentKind::lock);
    const auto modules = lock.at("activation_order").get<std::vector<std::string>>();
    ModuleHost host{linked_modules()};
    const bool started = host.start(modules);
    const bool inspected = started && host.invoke("foundation.lifecycle");
    host.stop();
    auto events = Json::array();
    for (const auto& entry : host.trace()) {
        events.push_back({{"module", entry.module}, {"event", lifecycle_name(entry.event)}, {"detail", entry.detail}});
    }
    std::cout << Json{{"activation_order", modules}, {"service_invoked", inspected}, {"lifecycle", events}}.dump() << '\n';
    return started ? 0 : 1;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
