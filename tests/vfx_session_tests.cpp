#include "apps/player/gameplay_slash.hpp"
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

assets::VfxCatalog effect(std::string bytes)
{
    auto hash = modules::sha256(bytes);
    Json entry{{"id", "sample"}, {"sha256", hash}, {"trigger", "startup"}, {"offset", {0, 0, 0}},
               {"scale", 1}, {"loop", false}, {"enabled", true}};
    return {Json::array({entry}), {{hash, std::move(bytes)}}};
}

assets::VfxCatalog asset(const fs::path& path)
{
    return effect(assets::read_file(path, 4194304));
}

void check_sprite_and_trail()
{
    const auto source = effect(R"({
      "schema_version":"0.1.0", "name":"Billboard axes", "duration":1, "seed":42, "layers":[],
      "nodes":[
        {"id":"ramp","type":"texture","parameters":{"width":8,"height":32,
          "graph":{"nodes":[{"id":"r","op":"gradient_linear","params":{"angle":90}}],"output":"r"}}},
        {"id":"material","type":"material","inputs":{"base_texture":"ramp"}},
        {"id":"sprite","type":"particle_system","inputs":{"sprite":"ramp"},
          "parameters":{"max_particles":1,"lifetime":1,"sprite_rows":2,"sprite_fps":4}},
        {"id":"origin","type":"emitter","inputs":{"particle":"sprite"},
          "parameters":{"shape":"point","velocity":0,"rate":0,"burst_count":1}},
        {"id":"sweep","type":"curve","parameters":{"position":{"value":[0,0,0],"track":[
          {"time":0,"value":[-1,0,0]},{"time":1,"value":[1,0,0]}]}}},
        {"id":"plain","type":"trail","inputs":{"source":"sweep"}},
        {"id":"textured","type":"trail","inputs":{"source":"sweep","material":"material"}}
      ]
    })");
    vfx::Session session(source);
    std::shared_ptr<const contracts::RenderTextureMip> saved;
    for (int i = 1; i <= 18; ++i) {
        session.advance();
        if (i != 5 && i != 18) continue;
        contracts::RenderSnapshot frame;
        session.append(frame);
        check(frame.vfx.size() == 3, "Expected sprite and two trails");
        const auto& sprite = frame.vfx.front();
        const auto& top = sprite.vertices.at(0);
        const auto& bottom = sprite.vertices.at(2);
        const auto row = i == 5 ? 0.f : .5f;
        check(top.position[1] > bottom.position[1] && top.uv[1] > bottom.uv[1] &&
              bottom.uv[1] > row && top.uv[1] < row + .5f, "Sprite inverted or wrong flipbook row");
        const auto& mask = frame.vfx[1].texture;
        check(mask && mask != sprite.texture && (!saved || saved == mask), "Missing shared trail mask");
        check(mask->rgba.at(3) == 0 && mask->rgba.back() == 0 &&
              mask->rgba.at((mask->height / 2) * 4 + 3) > 250, "Hard trail edges or dim centre");
        check(frame.vfx[2].texture == sprite.texture, "Authored trail texture replaced");
        saved = mask;
    }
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
    check_sprite_and_trail();
    auto effects = asset(library / "sword_strike.json");
    {
        auto input = effects;
        input.effects[0]["trigger"] = "player_slash";
        auto hit = input.effects[0];
        hit["id"] = "impact";
        hit["trigger"] = "player_hit";
        input.effects.push_back(hit);
        vfx::Session session(input);
        runtime::GameplaySlash slash;
        for (int i = 0; i < 90; ++i) {
            slash.advance(true, 0.);
            check(slash.triggered() == (i == 0), "A held decision must not flood AetherFX");
            session.trigger("player_slash", {});
            session.advance();
        }
        slash.advance(false, 0.);
        slash.advance(true, 0.);
        check(slash.triggered(), "A second click should restart the swipe");
        session.trigger("player_hit", {});
        const auto evidence = session.evidence();
        check(evidence.at("peak") == 2 && evidence.at("dropped") == 0 &&
              evidence.at("started").at("impact") == 1, "One active slash must leave room for impact effects");
    }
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
