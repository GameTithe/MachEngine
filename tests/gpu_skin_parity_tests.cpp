#include "engine/assets/render_asset.hpp"
#include "engine/contracts/animation_pose.hpp"
#include "engine/modules/module_host.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/platform/win32/window.hpp"
#include "engine/render/dx12_renderer.hpp"
#include "engine/render/dx12_scene_shaders.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "dx12_test.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_danimation();
ModuleDefinition RegisterModule_maha_dworld();
ModuleDefinition RegisterModule_maha_drender_ddx12();
ModuleDefinition RegisterModule_maha_drender_dcore();
}

namespace {

using namespace maha;
using modules::Json;
using kernel::Vec3;
using render::Dx12Renderer;

constexpr double tolerance_m = 1e-4;
constexpr std::array<std::uint64_t, 3> ticks{0, 30, 60};
constexpr std::array reference_fields{"bind_position", "tick_30_position", "tick_60_position"};

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T take(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

template<class T>
std::string rejected(const kernel::Result<T>& result, std::string_view expected)
{
    check(!result && result.error().code == expected, std::string("Expected ") + std::string(expected)
        + (result ? ", got success" : ", got " + result.error().code));
    return result.error().code;
}

Vec3 as_vec(const std::array<float, 3>& p) { return {p[0], p[1], p[2]}; }

Vec3 as_vec(const Json& p) { return {p.at(0).get<double>(), p.at(1).get<double>(), p.at(2).get<double>()}; }

Json point(Vec3 value) { return {value.x, value.y, value.z}; }

double error(Vec3 a, Vec3 b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

Vec3 translation(const kernel::Mat4& matrix)
{
    const auto& row = matrix.rows[3];
    return {row[0], row[1], row[2]};
}

Json compare(const render::SkinReadback& gpu, const Json& cooked, const animation::PosePalette& pose,
             const Json& reference, std::string_view expected_field, const kernel::Mat4& entity_world,
             double& maximum_error)
{
    const auto& vertices = cooked.at("vertices");
    const auto& skin = cooked.at("skin");
    check(gpu.tick == pose.fixed_tick && gpu.mesh_draw == 0 && gpu.positions_m.size() == vertices.size()
        && gpu.scene_fence > 0 && gpu.copy_fence > gpu.scene_fence, "GPU output does not identify the submitted pose");
    auto points = Json::array();
    double frame_error = 0;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto input = as_vec(vertices[i].at("position"));
        const animation::SkinInfluences influence{skin.at("joints").at(i).get<std::array<std::size_t, 4>>(),
            skin.at("weights").at(i).get<std::array<double, 4>>()};
        const auto cpu = take(animation::skin_position(input, influence, pose.joint_palette));
        const auto actual = as_vec(gpu.positions_m[i]);
        const auto error_m = error(actual, cpu);
        check(error_m <= tolerance_m, "GPU skinned position exceeded the CPU tolerance");
        frame_error = std::max(frame_error, error_m);
        const auto world = kernel::Vec4{cpu.x, cpu.y, cpu.z, 1} * entity_world;
        check(error(actual, {world.x, world.y, world.z}) > 0.25, "GPU readback incorrectly baked in the entity world transform");
        if (i == 1) {
            const auto golden = as_vec(reference.at(expected_field));
            check(error(cpu, golden) <= tolerance_m && error(actual, golden) <= tolerance_m,
                "The measured CPU or GPU 2-joint vertex disagrees with the independent fixture");
        }
        points.push_back({{"vertex", i}, {"cpu_m", point(cpu)}, {"gpu_m", point(actual)}, {"error_m", error_m}});
    }
    maximum_error = std::max(maximum_error, frame_error);
    return {{"tick", gpu.tick}, {"mesh_draw", gpu.mesh_draw}, {"scene_fence", gpu.scene_fence},
        {"copy_fence", gpu.copy_fence}, {"max_error_m", frame_error}, {"vertices", std::move(points)}};
}

Json verify_rejection(Dx12Renderer& renderer, const contracts::RenderSnapshot& valid,
                      const render::SkinReadback& last, const std::filesystem::path& artifact_dir)
{
    auto malformed = valid;
    auto palette = std::make_shared<contracts::RenderPose>(*valid.mesh_draws.front().pose);
    palette->joint_palette.clear();
    malformed.mesh_draws.front().pose = std::move(palette);
    const auto stats = renderer.stats();
    std::string wrong_layout(render::scene_shader);
    wrong_layout.replace(wrong_layout.find("row_major"), sizeof("row_major") - 1, "column_major");
    const auto palette_error = rejected(renderer.draw(malformed, false), "E_RENDER_PALETTE");
    const auto layout_error = rejected(renderer.install_scene_pipeline(render::scene_render_graph(), wrong_layout), "E_DX12_SHADER_LAYOUT");
    const auto frame_error = rejected(renderer.readback_skin(valid.tick + 1, 0), "E_SKIN_READBACK_FRAME");
    const auto draw_error = rejected(renderer.readback_skin(valid.tick, 1), "E_SKIN_READBACK_DRAW");
    check(renderer.stats().submitted_frames == stats.submitted_frames
        && renderer.stats().pipeline_generation == stats.pipeline_generation
        && renderer.stats().signaled_fences == stats.signaled_fences, "A rejected case changed the live pipeline or submitted commands");

    const auto retained = take(renderer.readback_skin(valid.tick, 0));
    check(retained.scene_fence == last.scene_fence && retained.positions_m == last.positions_m
        && retained.copy_fence > last.copy_fence, "Rejected check changed the last valid GPU pose");
    const auto retained_frame = artifact_dir / "retained-frame.bmp";
    take(renderer.capture_bmp(retained_frame));
    const auto valid_bmp = assets::read_file(artifact_dir / "tick-60.bmp", assets::max_pixels_bytes);
    check(assets::read_file(retained_frame, assets::max_pixels_bytes) == valid_bmp,
        "Rejected palette or shader changed the last verified frame");
    return {{"palette", palette_error}, {"shader_layout", layout_error}, {"unexpected_tick", frame_error},
        {"wrong_draw", draw_error}, {"retained_frame_sha256", modules::sha256(valid_bmp)},
        {"retained_scene_fence", retained.scene_fence}, {"retained_copy_fence", retained.copy_fence}};
}

}

int wmain(int argc, wchar_t** argv)
try {
    check(argc == 5, "Expected project, asset UUID, CPU reference and output directory");
    const std::filesystem::path project(argv[1]), reference_file(argv[3]), artifact_dir(argv[4]);
    const auto raw_id = std::filesystem::path(argv[2]).u8string();
    const auto id = take(kernel::Uuid::parse(std::string(raw_id.begin(), raw_id.end())));
    const auto ready = assets::read_ready_asset(project, id);
    check(ready.has_value(), "Expected a verified cooked asset from the GPU parity fixture");
    const auto reference = Json::parse(assets::read_file(reference_file, assets::max_ready_bytes));
    const auto asset = assets::load_render_asset(*ready);
    const auto part = std::ranges::find_if(asset.parts, [](const auto& entry) { return entry.skin.has_value(); });
    check(part != asset.parts.end() && asset.geometry->primitives[part->primitive].skinned
        && error(translation(part->bind_world), as_vec(reference.at("mesh_node_world"))) <= tolerance_m,
        "GPU fixture lacks the expected skinned node with a nonidentity bind transform");
    check(part->primitive == 0, "GPU probe expects the CPU fixture's first cooked primitive");
    const auto& primitive = ready->metadata.at("meshes").at(0).at("primitives").at(0);

    const std::array definitions{modules::RegisterModule_maha_dassets(), modules::RegisterModule_maha_danimation(),
        modules::RegisterModule_maha_dworld(), modules::RegisterModule_maha_drender_ddx12(),
        modules::RegisterModule_maha_drender_dcore()};
    const std::array<std::string, 5> selection{"maha.assets", "maha.animation", "maha.world",
        "maha.render.dx12", "maha.render.core"};
    modules::ModuleHost host{definitions};
    check(host.start(selection) && host.invoke(host.owner_of("maha.animation"), "animation.pose")
        && host.invoke(host.owner_of("maha.render.core"), "render.submission")
        && host.invoke(host.owner_of("maha.render.dx12"), "gpu.device"), "GPU parity native closure could not start");

    auto rig = take(animation::Rig::from_cooked(ready->metadata, *part->skin));
    const auto skeleton = rig.skeleton_sha256();
    animation::Animator animator(std::move(rig));
    const auto clip = std::make_shared<const animation::Clip>(take(animation::Clip::from_cooked(ready->metadata, 0)));
    auto window = take(platform::Window::create(L"MachEngine GPU skin parity", 400, 320, false));
    const auto hwnd = static_cast<HWND>(window.native_handle());
    RECT client{};
    check(GetClientRect(hwnd, &client), "Could not query the GPU verification surface");
    const auto width = static_cast<unsigned>(client.right - client.left);
    const auto height = static_cast<unsigned>(client.bottom - client.top);
    auto renderer = take(maha::dx12_test::create_renderer(hwnd, width, height, true));
    rejected(renderer.readback_skin(0, 0), "E_SKIN_READBACK_FRAME");

    const auto view = take(kernel::look_to_lh({7, 0, 1.2}, {-1, 0, 0}, {0, 0, 1}));
    const auto projection = take(kernel::perspective_lh(kernel::radians_from_degrees(65),
        static_cast<double>(width) / height, 0.1, 10));
    const auto world = take(kernel::local_matrix(kernel::Transform{{2, 0.5, 0.7}, {0, 0, std::sin(0.125), std::cos(0.125)}, {1, 1, 1}}));
    contracts::RenderSnapshot snapshot;
    snapshot.view_projection = view * projection;
    auto frames = Json::array();
    double maximum_error = 0;
    render::SkinReadback last;
    for (std::size_t i = 0; i < ticks.size(); ++i) {
        if (i == 1) take(animator.on_event(0, clip, animation::Playback::once));
        const auto tick = ticks[i];
        const auto pose = take(animator.sample(tick));
        snapshot.tick = tick;
        snapshot.mesh_draws = {{asset.geometry, part->primitive, world,
            std::make_shared<const contracts::RenderPose>(contracts::RenderPose{tick, pose.joint_palette})}};
        take(renderer.draw(snapshot, false));
        last = take(renderer.readback_skin(tick, 0));
        frames.push_back(compare(last, primitive, pose, reference, reference_fields[i], world, maximum_error));
        take(renderer.capture_bmp(artifact_dir / ("tick-" + std::to_string(tick) + ".bmp")));
    }
    const auto rejected_cases = verify_rejection(renderer, snapshot, last, artifact_dir);
    take(renderer.wait_idle());
    const auto stats = renderer.stats();
    const auto errors = renderer.validation_errors();
    check(errors.empty() && stats.debug_layer && stats.skinned_draws == ticks.size() && stats.scene_frames == ticks.size(),
        errors.empty() ? "GPU parity did not use the production scene graph" : errors.front().message);
    check(stats.completed_fence == stats.signaled_fences, "GPU verification completed without retiring all submitted work");
    take(renderer.resize(0, 0));
    rejected(renderer.readback_skin(snapshot.tick, 0), "E_SKIN_READBACK_FRAME");

    const Json result{{"status", "passed"}, {"gpu", {{"adapter", stats.adapter}, {"submitted_frames", stats.scene_frames},
        {"skinned_draws", stats.skinned_draws}, {"debug_layer", stats.debug_layer}, {"error_corruption_count", errors.size()},
        {"completed_fence", stats.completed_fence}}}, {"executed_modules", selection},
        {"asset_id", id.str()}, {"cooked_sha256", ready->record.at("asset_sha256")}, {"skeleton_sha256", skeleton},
        {"clip", clip->name()}, {"mesh_node_bind_m", point(translation(part->bind_world))}, {"entity_world", world.rows},
        {"tolerance_m", tolerance_m}, {"max_error_m", maximum_error}, {"frames", frames}, {"negative", rejected_cases}};
    std::cout << result.dump() << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
