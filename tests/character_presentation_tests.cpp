#include "engine/modules/module_host.hpp"
#include "modules/maha.presentation.character/presentation.hpp"

#include <array>
#include <cmath>
#include <numbers>
#include <iostream>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dpresentation_dcharacter();
}

int main()
try {
    using namespace maha;
    using nlohmann::json;
    const auto check = [](bool passed, const char* message) {
        if (!passed) throw std::runtime_error(message);
    };
    const std::array definitions{
        modules::ModuleDefinition{.id = "maha.animation", .register_services = [](modules::ModuleContext& ctx) {
            ctx.service("animation.pose", [] {});
        }},
        modules::ModuleDefinition{.id = "maha.render.core"},
        modules::RegisterModule_maha_dpresentation_dcharacter(),
    };
    const std::array<std::string, 3> order{"maha.animation", "maha.render.core", presentation::module_id};
    modules::ModuleHost host(definitions);
    check(host.start(order), "Presentation fixture did not register");

    constexpr auto actor_id = "68000000-0000-4000-8000-000000000001";
    constexpr auto mesh_id = "68000000-0000-4000-8000-000000000010";
    const auto actor = *kernel::Uuid::parse(actor_id);
    const auto mesh = *kernel::Uuid::parse(mesh_id);
    const json section{{"actor", actor_id}, {"mesh_entity", mesh_id}, {"node", 0}};
    const json settings{{"head_sections", json::array({section})}};
    const auto configured = presentation::CharacterPresentation::create(host, settings);
    check(configured.has_value(), "Valid presentation settings were rejected");
    auto duplicate = settings;
    duplicate["head_sections"].push_back(section);
    check(!presentation::CharacterPresentation::create(host, duplicate), "Duplicate skin section was accepted");
    auto invalid = settings;
    invalid["head_sections"][0]["node"] = -1;
    check(!presentation::CharacterPresentation::create(host, invalid), "Negative skin node was accepted");

    const kernel::Handle target{3, 0, 1};
    const auto owner_view = camera::ViewDescription{.target = target, .view_id = 17};
    const presentation::OwnerHeadView local{actor, target, 17, true, true, true};
    const auto head = configured->visibility(mesh, 0, 3, &owner_view, &local);
    check(!head.visible && head.casts_shadow, "Local head was visible or lost its shadow");
    const auto body = configured->visibility(mesh, 1, 3, &owner_view, &local);
    check(body.visible && body.casts_shadow, "Local view hid another skin section");
    const auto world_view = camera::ViewDescription{.target = target, .view_id = 18};
    check(configured->visibility(mesh, 0, 3, &world_view, &local).visible, "Another view lost the actor's head");
    check(configured->visibility(mesh, 0, 4, &owner_view, &local).visible, "Stale owner hid a section in a new world");
    const auto different_target = camera::ViewDescription{.target = kernel::Handle{3, 1, 1}, .view_id = 17};
    check(configured->visibility(mesh, 0, 3, &different_target, &local).visible, "Foreign target hid the actor's head");
    auto loadout = settings;
    loadout["loadout"] = {{"actor",actor_id},{"weapon",mesh_id}};
    const auto equipped = presentation::CharacterPresentation::create(host, loadout);
    check(equipped.has_value(), "Loadout was rejected");
    std::array<contracts::DrawInstance,3> draws{};
    draws[0].entity = actor;
    draws[0].world.rows[3] = {2,3,1,1};
    draws[1].entity = mesh;
    draws[1].world.rows[3] = {2,3.5,1.75,1};
    equipped->face_aim(draws, std::numbers::pi / 2);
    const auto near = [](double a, double b) { return std::abs(a-b) < 1e-8; };
    check(near(draws[0].world.rows[3][0],2) && near(draws[0].world.rows[3][1],3) &&
          near(draws[0].world.rows[0][1],1), "Turning displaced the actor");
    check(near(draws[1].world.rows[3][0],1.5) && near(draws[1].world.rows[3][1],3) &&
          near(draws[1].world.rows[3][2],1.75) && near(draws[1].world.rows[0][1],1),
          "Weapon did not follow the actor's yaw around its foot pivot");
    check(draws[2].world.rows == kernel::Mat4::identity().rows, "Aim affected an unrelated draw");
    auto swing = kernel::Mat4::identity();
    swing.rows[3][0] = 0.4;
    equipped->face_aim(draws, std::numbers::pi / 2, &swing);
    check(near(draws[1].world.rows[3][0],1.5) && near(draws[1].world.rows[3][1],3.4),
          "Attack arm offset was applied in world rather than actor space");
    loadout["loadout"]["weapon"] = actor_id;
    check(!presentation::CharacterPresentation::create(host, loadout), "Actor equipped itself");
    host.stop();
    check(!presentation::CharacterPresentation::create(host, settings), "Stopped presentation provider accepted a request");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
