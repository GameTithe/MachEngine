#include "engine/assets/ready.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/vfx/session.hpp"

#include <cmath>
#include <iostream>
#include <numbers>

using namespace maha;
using modules::Json;
namespace fs = std::filesystem;

namespace {

void check(bool ok, const std::string& message)
{
    if (!ok) throw std::runtime_error(message);
}

assets::VfxCatalog asset(const fs::path& path)
{
    auto bytes = assets::read_file(path, 4194304);
    auto hash = modules::sha256(bytes);
    Json entry{{"id", "sample"}, {"sha256", hash}, {"trigger", "startup"}, {"offset", {0, 0, 0}},
               {"scale", 1}, {"loop", false}, {"enabled", true}};
    return {Json::array({entry}), {{hash, std::move(bytes)}}};
}

void inspect(const fs::path& path)
{
    auto catalog = asset(path);
    vfx::Session session(catalog);
    std::size_t peak{};
    for (int i = 0; i < 90; ++i) {
        session.advance();
        if (i % 5 != 0) continue;
        contracts::RenderSnapshot frame;
        session.append(frame);
        std::size_t vertices{};
        for (const auto& batch : frame.vfx) {
            check(!batch.vertices.empty() && batch.vertices.size() % 3 == 0, "Incomplete triangles");
            vertices += batch.vertices.size();
            for (const auto& vertex : batch.vertices) {
                for (float x : vertex.position) check(std::isfinite(x), "Invalid vertex");
                for (float x : vertex.color) check(std::isfinite(x), "Invalid tint");
            }
        }
        peak = std::max(peak, vertices);
    }
    std::cout << path.stem().string() << " peak=" << peak << " truncated=" << session.evidence().at("truncated_frames") << '\n';
    check(peak != 0, "No visible geometry for " + path.stem().string());
}

}

int wmain(int argc, wchar_t** argv) try {
    check(argc >= 2, "Missing AetherFX examples directory");
    const fs::path library = argv[1];
    auto effects = asset(library / "sword_strike.json");
    {
        auto directional = effects;
        auto& bytes = directional.documents.begin()->second;
        auto effect = Json::parse(bytes);
        for (auto& node : effect.at("nodes")) {
            if (node.at("type") == "light") node.at("parameters")["position"] = {0, 1, -3};
        }
        bytes = effect.dump();
        vfx::Session forward(directional);
        forward.trigger("startup", {}, std::numbers::pi / 2);
        forward.advance();
        contracts::RenderSnapshot frame;
        forward.append(frame);
        check(frame.vfx_lights.size() == 2 && frame.vfx_lights[0].position[0] == 3 &&
              frame.vfx_lights[1].position[1] == 3 && frame.vfx_lights[0].position[2] == 1,
              "AetherFX -Z must follow attack yaw and Y must become height");
    }
    {
        auto each = effects;
        auto& bytes = each.documents.begin()->second;
        auto effect = Json::parse(bytes);
        effect["duration"] = 30.5 / 60.;
        bytes = effect.dump();
        each.effects[0]["loop"] = true;
        vfx::Session loop(each);
        contracts::RenderSnapshot first, third;
        for (int i = 0; i < 3; ++i) loop.advance();
        loop.append(first);
        for (int i = 0; i < 61; ++i) loop.advance();
        loop.append(third);
        check(!first.vfx.empty() && first.vfx.size() == third.vfx.size() &&
              first.vfx.front().vertices[0].position == third.vfx.front().vertices[0].position,
              "Loop duration rounded down every cycle");
    }
    auto hit = effects.effects.at(0);
    hit.update(Json{{"trigger", "hit"}, {"id", "impact"}, {"offset", {1, 2, 3}}});
    effects.effects.push_back(hit);
    effects.effects[0]["loop"] = true;
    vfx::Session session(effects);
    check(session.evidence().at("compiled") == 1 && session.evidence().at("active") == 1, "Compiled plan reuse");
    session.trigger("death", {});
    session.trigger("hit", {4, 5, 6});
    for (int i = 0; i < 3; ++i) session.advance();
    contracts::RenderSnapshot a, b;
    session.append(a);
    session.append(b);
    check(!a.vfx.empty() && a.vfx.size() == b.vfx.size() && a.vfx.size() % 2 == 0, "Pause/trigger");
    const auto& first = a.vfx.front();
    const auto& second = a.vfx.at(a.vfx.size() / 2);
    check(first.vertices[0].position == b.vfx.front().vertices[0].position, "Draw advanced time");
    for (int axis = 0; axis < 3; ++axis)
        check(std::abs(second.vertices[0].position[axis] - first.vertices[0].position[axis] - (5 + 2 * axis)) < .001,
              "Event position and offset");
    for (int i = 0; i < 30; ++i) session.advance();
    contracts::RenderSnapshot replay;
    session.append(replay);
    check(session.evidence().at("active") == 1 && !replay.vfx.empty() &&
          replay.vfx.front().vertices[0].position == first.vertices[0].position, "Fixed tick loop");
    session.trigger("hit", {});
    session.reset();
    check(session.evidence().at("active") == 1, "Old-world effect survived restart");
    for (int i = 0; i < 64; ++i) session.trigger("hit", {});
    check(session.evidence().at("active") == 64 && session.evidence().at("dropped") == 1, "Instance budget");
    session.reset();
    check(session.evidence().at("active") == 1, "Instance budget did not recover");
    if (argc == 3) {
        for (const auto& item : fs::directory_iterator(library))
            if (item.path().extension() == ".json" && item.path().stem() != "meteor") inspect(item.path());
    } else {
        for (auto example : {"lightning_strike", "sword_strike", "fire_aoe", "ice_aoe", "campfire"})
            inspect(library / (std::string(example) + ".json"));
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
