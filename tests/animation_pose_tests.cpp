#include "engine/contracts/animation_pose.hpp"

#include "engine/kernel/fixed_clock.hpp"
#include "engine/modules/module_host.hpp"

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_danimation();
}

namespace {

using nlohmann::json;
using namespace maha::animation;
using maha::kernel::Mat4;
using maha::kernel::Vec3;

void check(bool value, std::string_view message)
{
    if (!value) throw std::runtime_error(std::string(message));
}

template<class Value>
Value value(maha::kernel::Result<Value> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    return std::move(*result);
}

void ok(const maha::kernel::Result<void>& result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
}

template<class Value>
void fails(const maha::kernel::Result<Value>& result, std::string_view code)
{
    check(!result && result.error().code == code, std::string("Expected ") + std::string(code));
}

json load(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    check(static_cast<bool>(stream), "Cannot open animation test input");
    return json::parse(stream);
}

void near(double actual, double expected, std::string_view label)
{
    if (!std::isfinite(actual) || std::abs(actual - expected) > 1e-4) {
        throw std::runtime_error(std::string(label) + " expected " + std::to_string(expected) + ", got " + std::to_string(actual));
    }
}

void near(Vec3 actual, const json& expected, std::string_view label)
{
    near(actual.x, expected.at(0).get<double>(), label);
    near(actual.y, expected.at(1).get<double>(), label);
    near(actual.z, expected.at(2).get<double>(), label);
}

Vec3 translation(const Mat4& matrix)
{
    return {matrix.rows[3][0], matrix.rows[3][1], matrix.rows[3][2]};
}

json point(Vec3 value) { return {value.x, value.y, value.z}; }

void identity(const Mat4& matrix)
{
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            near(matrix.rows[row][column], row == column ? 1 : 0, "Bind palette matrix");
        }
    }
}

json replay(const Rig& rig, const std::shared_ptr<const Clip>& clip, const json& events, unsigned samples_per_second)
{
    Animator animation(rig);
    std::size_t next_event{};
    json emitted = json::array();
    for (unsigned frame = 0; frame <= samples_per_second * 2; ++frame) {
        const auto tick = frame * maha::kernel::FixedClock::ticks_per_second / samples_per_second;
        while (next_event < events.size() && events.at(next_event).at("tick").get<unsigned>() <= tick) {
            const auto& event = events.at(next_event++);
            if (event.at("select").get<bool>()) {
                ok(animation.on_event(event.at("tick").get<unsigned>(), clip, Playback::once));
            }
            emitted.push_back(event);
        }
        check(value(animation.sample(tick)).fixed_tick == tick, "Sample did not preserve authoritative gameplay tick");
    }
    check(next_event == events.size(), "Presentation cadence changed gameplay event completion");
    return emitted;
}

json verify(const json& cooked, const json& foreign, const json& reference)
{
    using namespace maha::modules;
    const std::array definitions{RegisterModule_maha_dassets(), RegisterModule_maha_danimation()};
    ModuleHost host(definitions);
    const std::array<std::string, 2> order{"maha.assets", "maha.animation"};
    check(host.start(order) && host.invoke("asset.registry") && host.invoke("animation.pose"),
        "Animation and asset providers did not become active");

    const auto rig = value(Rig::from_cooked(cooked));
    const auto clip = std::make_shared<Clip>(value(Clip::from_cooked(cooked, 0)));
    check(clip->name() == "attack-and-step" && clip->duration_seconds() == 1, "Loaded wrong animation clip");
    const auto mismatched = std::make_shared<Clip>(value(Clip::from_cooked(foreign, 0)));
    const auto& bind_local = cooked.at("nodes").at(1).at("local");
    const auto& foreign_local = foreign.at("nodes").at(1).at("local");
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            near(bind_local.at(row).at(column).get<double>(), foreign_local.at(row).at(column).get<double>(),
                "Alternate fixture has the same bind matrices");
        }
    }
    check(cooked.at("nodes").at(1).at("rest_trs") != foreign.at("nodes").at(1).at("rest_trs"),
        "Alternate fixture must decompose rest pose differently");
    check(rig.skeleton_sha256() != value(Rig::from_cooked(foreign)).skeleton_sha256(), "Fixture rig identities collide");
    Animator animator(rig);
    const auto bind = value(animator.sample(0));
    check(bind.joint_palette.size() == 2, "Expected two joints");
    for (const auto& joint : bind.joint_palette) identity(joint);
    near(translation(bind.node_globals.at(0)), reference.at("mesh_node_world"), "Mesh node offset");
    near(translation(bind.node_globals.at(4)), reference.at("matrix_only_world"), "Static matrix-only child");

    const auto& triangle = cooked.at("meshes").at(0).at("primitives").at(0);
    const auto vertex = triangle.at("vertices").at(1).at("position").get<std::array<double, 3>>();
    const Vec3 input{vertex[0], vertex[1], vertex[2]};
    SkinInfluences skin{
        triangle.at("skin").at("joints").at(1).get<std::array<std::size_t, 4>>(),
        triangle.at("skin").at("weights").at(1).get<std::array<double, 4>>(),
    };
    near(value(skin_position(input, skin, bind.joint_palette)), reference.at("bind_position"), "Bind-skinned position");
    auto offset = Mat4::identity();
    offset.rows[3][1] = -1;
    const std::array sockets{Socket{"hand", 1, offset}};

    ok(animator.on_event(0, clip, Playback::once));
    const auto before_step = value(animator.sample(29));
    near(before_step.node_globals.at(3).rows[3][2], reference.at("step_before").get<double>(), "STEP before key");
    const auto halfway = value(animator.sample(30));
    near(halfway.node_globals.at(3).rows[3][2], reference.at("step_at_key").get<double>(), "STEP exact key");
    const auto blended = value(skin_position(input, skin, halfway.joint_palette));
    near(blended, reference.at("tick_30_position"), "45-degree short arc and two weights");

    const auto finished = value(animator.sample(60, sockets));
    const auto rotated = value(skin_position(input, skin, finished.joint_palette));
    near(rotated, reference.at("tick_60_position"), "90-degree two-weight skinning");
    near(translation(finished.sockets.at(0).asset_space), reference.at("tick_60_socket"), "Parent-first asset socket");
    near(finished.node_globals.at(3).rows[0][2], reference.at("rotated_signed_scale_x_to_z").get<double>(), "Signed scale with rest rotation");
    near(finished.node_globals.at(3).rows[3][2], reference.at("step_at_end").get<double>(), "STEP final key");
    near(value(skin_position(input, skin, value(animator.sample(90)).joint_palette)), reference.at("tick_60_position"), "Clamped one-shot");

    fails(animator.on_event(61, mismatched, Playback::once), "E_ANIMATION_SKELETON");
    fails(animator.on_event(61, clip, Playback::once, Motion::root_motion), "E_ANIMATION_OWNERSHIP");
    near(value(skin_position(input, skin, value(animator.sample(70)).joint_palette)), reference.at("tick_60_position"), "Rejected event retained active clip");
    ok(animator.on_event(100, clip, Playback::loop));
    fails(animator.on_event(99, clip, Playback::loop), "E_ANIMATION_TICK");
    auto earlier = animator.sample(99);
    fails(earlier, "E_ANIMATION_TICK");
    const auto loop = value(animator.sample(160));
    near(value(skin_position(input, skin, loop.joint_palette)), reference.at("bind_position"), "Loop wraps to beginning");
    near(loop.node_globals.at(3).rows[3][2], reference.at("step_before").get<double>(), "Loop cleared final STEP key");
    near(value(animator.sample(190)).node_globals.at(3).rows[3][2], reference.at("step_at_key").get<double>(), "Loop exact STEP key");
    auto transition = animator;
    auto strike = animator;
    ok(strike.on_event(190, clip, Playback::once, Motion::in_place, 10, ClipTiming{30,6,22}));
    const auto contact = [&](std::uint64_t t) { return value(strike.sample(t)).node_globals.at(3).rows[3][2]; };
    near(contact(196), reference.at("step_at_key"), "Contact coincides with first damage tick");
    near(value(skin_position(input, skin, value(strike.sample(212)).joint_palette)), reference.at("tick_60_position"),
         "Attack recovers at the end of the game window");
    ok(strike.on_event(213, clip, Playback::once, Motion::in_place, 3, ClipTiming{30,0,1}));
    near(contact(213), reference.at("step_at_key"), "Zero windup starts at contact");
    fails(strike.on_event(214, clip, Playback::once, Motion::in_place, 0, ClipTiming{30,6,6}), "E_ANIMATION_TIMING");
    fails(strike.on_event(214, clip, Playback::loop, Motion::in_place, 0, ClipTiming{30,6,22}), "E_ANIMATION_TIMING");
    ok(transition.on_event(190, clip, Playback::loop, Motion::in_place, 6));
    const auto height = [&](std::uint64_t tick) { return value(transition.sample(tick)).node_globals.at(3).rows[3][2]; };
    const double start = reference.at("step_at_key"), end = reference.at("step_before");
    near(height(190), start, "Blend retains previous pose");
    near(height(193), (start + end) * .5, "Half blend");
    ok(transition.on_event(193, clip, Playback::loop, Motion::in_place, 4));
    near(height(193), (start + end) * .5, "Interrupted blend is continuous");
    near(height(197), end, "Transition complete");

    const std::array bad_sockets{sockets[0], sockets[0]};
    fails(animator.sample(160, bad_sockets), "E_ANIMATION_SOCKET");
    auto invalid_skin = skin;
    invalid_skin.weights = {};
    fails(skin_position(input, invalid_skin, bind.joint_palette), "E_ANIMATION_WEIGHT");
    invalid_skin = skin;
    invalid_skin.weights[1] = -0.25;
    fails(skin_position(input, invalid_skin, bind.joint_palette), "E_ANIMATION_WEIGHT");
    auto unsupported = cooked;
    unsupported["animation"]["clips"][0]["tracks"][0]["interpolation"] = "CUBICSPLINE";
    fails(Clip::from_cooked(unsupported, 0), "E_ANIMATION_INTERPOLATION");
    auto root_motion = cooked;
    root_motion["animation"]["motion"] = "root_motion";
    fails(Clip::from_cooked(root_motion, 0), "E_ANIMATION_OWNERSHIP");

    const auto& events = reference.at("gameplay_events");
    for (const unsigned cadence : {30U, 60U, 144U}) {
        check(replay(rig, clip, events, cadence) == events, "Animation sample cadence changed authoritative gameplay events");
    }
    host.stop();
    check(!host.invoke("animation.pose"), "Stopped animation provider stayed registered");
    return {
        {"skeleton_sha256", rig.skeleton_sha256()}, {"clip", clip->name()}, {"ticks_per_second", 60},
        {"bind_palette", {bind.joint_palette.at(0).rows, bind.joint_palette.at(1).rows}},
        {"tick_30_skin", point(blended)}, {"tick_60_skin", point(rotated)}, {"tick_60_socket", point(translation(finished.sockets.at(0).asset_space))},
        {"tick_60_palette", {finished.joint_palette.at(0).rows, finished.joint_palette.at(1).rows}},
        {"step_before_after_end", {before_step.node_globals.at(3).rows[3][2], halfway.node_globals.at(3).rows[3][2],
            finished.node_globals.at(3).rows[3][2]}},
        {"cadences", {30, 60, 144}}, {"gameplay_events", events},
        {"checks", {{"native_providers", "passed"}, {"bind_pose", "passed"}, {"slerp_and_two_weights", "passed"},
            {"socket", "passed"}, {"step_and_loop", "passed"}, {"fixed_tick_events", "passed"}, {"wrong_skeleton", "passed"},
            {"invalid_weights", "passed"}, {"unsupported_interpolation", "passed"}, {"transform_ownership", "passed"}}},
    };
}

}

int wmain(int argc, wchar_t** argv)
{
    try {
        check(argc == 4, "Expected the cook, alternate skeleton and reference paths");
        std::cout << verify(load(argv[1]), load(argv[2]), load(argv[3])).dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
