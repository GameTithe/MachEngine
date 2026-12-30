#include "engine/script/runtime.hpp"
#include "engine/world/world.hpp"

#include <iostream>
#include <nlohmann/json.hpp>

// Probe new gameplay with the Player sandbox before spending any art requests or GPU time.
int main() try
{
    const auto text = nlohmann::json::parse(std::cin).get<std::string>();
    auto world = maha::world::AuthoringWorld{}.create_play_world();
    auto checked = maha::script::Runtime::create_gameplay(*world, text);
    if (!checked) {
        const auto& error = checked.error();
        std::cout << nlohmann::json{{"code",error.code},{"message",error.message}}.dump() << '\n';
        return 1;
    }
    std::cout << "{}\n";
    return 0;
}
catch (const std::exception&)
{
    return 2;
}
