#include "apps/player/gameplay_slash.hpp"
#include "engine/platform/win32/window.hpp"
#include "engine/render/dx12_renderer.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "dx12_test.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using namespace maha::contracts;
using maha::render::Dx12Renderer;

void require(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<typename T>
T checked(maha::kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

RenderVfxBatch quad(float z, std::array<float, 4> color, RenderVfxBlend blend = RenderVfxBlend::alpha)
{
    RenderVfxBatch batch;
    batch.blend = blend;
    const RenderVfxVertex tl{{-1, 1, z}, {0, 0}, color}, tr{{1, 1, z}, {1, 0}, color};
    const RenderVfxVertex bl{{-1, -1, z}, {0, 1}, color}, br{{1, -1, z}, {1, 1}, color};
    batch.vertices = {tl, tr, bl, bl, tr, br};
    return batch;
}

using Rgb = std::array<int, 3>;

Rgb pixel(Dx12Renderer& renderer, std::string_view name, unsigned x = 64, unsigned y = 64)
{
    const auto path = "dx12-vfx-" + std::string(name) + ".bmp";
    checked(renderer.capture_bmp(path));
    std::ifstream input(path, std::ios::binary);
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    input.read(reinterpret_cast<char*>(&file), sizeof(file));
    input.read(reinterpret_cast<char*>(&info), sizeof(info));
    require(input && file.bfType == 0x4D42 && info.biBitCount == 32 && info.biWidth > static_cast<LONG>(x) &&
            -info.biHeight > static_cast<LONG>(y), "expected a top-down BGRA8 capture");
    input.seekg(file.bfOffBits + (y * info.biWidth + x) * 4);
    std::array<unsigned char, 4> bgra{};
    input.read(reinterpret_cast<char*>(bgra.data()), bgra.size());
    require(input.good(), "truncated capture");
    return {bgra[2], bgra[1], bgra[0]};
}

void expect_rgb(Rgb actual, Rgb expected, std::string_view message)
{
    for (int i = 0; i < 3; ++i) require(std::abs(actual[i] - expected[i]) <= 2, message);
}

void check_gameplay_slash(Dx12Renderer& renderer)
{
    maha::runtime::GameplaySlash slash;
    RenderSnapshot scene;
    checked(renderer.draw(scene, false));
    const auto baseline = pixel(renderer, "slash-idle");
    for (int tick = 0; tick < 6; ++tick) slash.advance(tick == 0, 0);
    slash.append(scene, {-1.27, 0, -0.5});
    require(scene.vfx.size() == 1 && slash.triggers() == 1, "expected one attack trail");
    checked(renderer.draw(scene, false));
    const auto color = pixel(renderer, "slash-sweep");
    require(color[2] > baseline[2] + 20, "attack trail was not visible in the DX12 target");
    for (int tick = 6; tick <= 12; ++tick) slash.advance(false, 0);
    scene.vfx.clear();
    slash.append(scene, {});
    require(scene.vfx.empty() && !slash.visible(), "attack trail did not expire");
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "slash-finished"), baseline, "expired trail left stale pixels");
}

void check_blending(Dx12Renderer& renderer)
{
    RenderSnapshot scene;
    scene.vfx = {quad(0.1F, {0, 1, 0, 0.5F}), quad(0.8F, {1, 0, 0, 1})};
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "sorted"), {128, 128, 0}, "alpha order depends on submission order");
    scene.vfx[0].vertices.insert(scene.vfx[0].vertices.end(), scene.vfx[1].vertices.begin(), scene.vfx[1].vertices.end());
    scene.vfx.resize(1);
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "sorted-batch"), {128, 128, 0}, "particles within an emitter must also be sorted");
    scene.vfx = {quad(0.9F, {1, 0, 0, 1}), quad(0.7F, {0, 0.5F, 0, 0.5F}, RenderVfxBlend::premultiplied),
                 quad(0.2F, {0, 0, 0.5F, 0.5F}, RenderVfxBlend::additive)};
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "blends"), {128, 128, 64}, "premultiplied or additive factor changed");

    scene.vfx = {quad(0.4F, {1, 1, 1, 1}), quad(0.6F, {0, 0, 0, 1})};
    scene.vfx[0].texture = std::make_shared<RenderTextureMip>(RenderTextureMip{
        2, 1, {255, 0, 0, 255, 0, 255, 0, 128}});
    for (int frame = 0; frame < 5; ++frame) checked(renderer.draw(scene, false));
    // Pixel centers are half a display pixel past these texel centers.
    expect_rgb(pixel(renderer, "sprite", 32), {252, 2, 0}, "left sprite texel incorrect");
    expect_rgb(pixel(renderer, "sprite", 96), {0, 128, 0}, "right sprite RGBA incorrect");

    scene.vfx[0].texture.reset();
    scene.vfx[0].shape = RenderVfxShape::soft_disc;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "disc"), {255, 255, 255}, "soft particle center lost");
    expect_rgb(pixel(renderer, "disc", 4, 4), {}, "soft particle has square corners");
    scene.vfx[0].shape = RenderVfxShape::beam;
    checked(renderer.draw(scene, false));
    require(pixel(renderer, "beam")[0] > 200 && pixel(renderer, "beam", 64, 2)[0] < 5,
            "beam should have a bright core and fading edges");
}

void check_material(Dx12Renderer& renderer)
{
    RenderSnapshot scene;
    scene.vfx = {quad(0.5F, {0, 0, 0, 1}), quad(0.7F, {0, 0, 0, 1})};
    auto& front = scene.vfx[0];
    front.rim = {1, 0.5F, 0};
    front.fresnel_power = 2;
    for (auto& v : front.vertices) v.normal = {1, 0, 0};
    checked(renderer.draw(scene, false));
    require(pixel(renderer, "rim")[0] > 230, "grazing surfaces lost their fresnel rim");
    for (auto& v : front.vertices) v.normal = {0, 0, -1};
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "face"), {}, "front faces should not have a bright rim");
    front.dissolve = 0.8F;
    front.noise = std::make_shared<RenderTextureMip>(RenderTextureMip{1, 1, {128, 128, 128, 255}});
    for (auto& v : front.vertices) v.color = {1, 0, 1, 1};
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "fresh"), {255, 0, 255}, "fresh surface dissolved at spawn");
    for (auto& v : front.vertices) v.age = 1;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "dissolved"), {}, "noise mask did not erase expired surface");
}

void check_depth(Dx12Renderer& renderer, bool mesh)
{
    RenderSnapshot scene;
    if (mesh) {
        auto asset = std::make_shared<RenderAsset>();
        asset->content_id = "vfx-occluder";
        RenderPrimitive plane;
        plane.vertices = {{{-1, -1, 0.5F}}, {{1, -1, 0.5F}}, {{0, 1, 0.5F}}};
        plane.indices = {0, 1, 2};
        asset->primitives.push_back(plane);
        asset->materials.push_back(RenderMaterial{.base_color = {0, 0, 0, 1}, .double_sided = true});
        scene.mesh_draws.push_back({asset});
    } else {
        auto cube = maha::kernel::Mat4::identity();
        cube.rows[3][2] = 1;
        scene.draws.push_back({"builtin.cube", cube, {0, 0, 0, 1}});
    }
    const auto prefix = std::string(mesh ? "scene" : "primitive");
    checked(renderer.draw(scene, false));
    const auto covered = pixel(renderer, prefix + "-opaque");
    scene.vfx = {quad(0.8F, {4, 0, 0, 1})};
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, prefix + "-behind"), covered, "VFX leaked through opaque depth");
    scene.vfx = {quad(0.4F, {0, 0, 1, 1})};
    scene.vfx[0].soft_distance = 0.4F;
    checked(renderer.draw(scene, false));
    const auto faded = pixel(renderer, prefix + "-soft");
    scene.vfx[0].soft_distance = 0;
    checked(renderer.draw(scene, false));
    const auto full = pixel(renderer, prefix + "-solid");
    require(covered[2] + 20 < faded[2] && faded[2] + 20 < full[2], "surface fade missing");
    if (!mesh) expect_rgb(faded, {0, 0, 64}, "surface fade must use world units");
    scene.vfx.clear();
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, prefix + "-reset"), covered, "stale VFX remained in the frame");
    scene.vfx_lights.push_back({{0, 0, 0.2F}, 0.4F, {20, 0, 0}});
    checked(renderer.draw(scene, false));
    const auto lit = pixel(renderer, prefix + "-point");
    require(lit[0] > covered[0] + 50 && lit[1] == covered[1], "point light did not illuminate the opaque surface");
    auto& light = scene.vfx_lights.front();
    light.radius = 0.2F;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, prefix + "-falloff"), covered, "point light outside its range changed the scene");
    light.radius = 0.5F;
    light.direction = {0, 0, -1};
    light.cone_cos = 0.7F;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, prefix + "-spot"), covered, "spot facing away from the surface was visible");
}

void check_particle_lighting(Dx12Renderer& renderer)
{
    RenderSnapshot scene;
    scene.vfx = {quad(0.5F, {1, 1, 1, 1})};
    scene.vfx[0].lit = true;
    scene.lighting.light_lux = 0;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "ambient"), {64, 64, 64}, "missing billboard ambient");
    scene.vfx_lights.push_back({{0, 0, 0.2F}, 1, {0, 0, 0.5F}});
    checked(renderer.draw(scene, false));
    const auto lit = pixel(renderer, "billboard");
    require(lit[2] > 165 && lit[0] < 70, "lit billboard ignored nearby blue light");
    scene.vfx[0].lit = false;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "unlit"), {255, 255, 255}, "unlit sprite changed with lighting");
}

void check_highlights(Dx12Renderer& renderer)
{
    RenderSnapshot scene;
    scene.vfx = {quad(0.7F, {0, 0, 0, 1}), quad(0.3F, {6, 0, 0, 1})};
    for (auto& v : scene.vfx[1].vertices) {
        v.position[0] *= 0.125F;
        v.position[1] *= 0.125F;
    }
    for (int frame = 0; frame < 3; ++frame) checked(renderer.draw(scene, false));
    const auto edge = pixel(renderer, "bloom", 74);
    require(edge[0] > 10 && edge[1] == 0 && edge[2] == 0, "missing local red glow outside the luminous quad");
    expect_rgb(pixel(renderer, "bloom", 108), {}, "highlight leaked across the screen");
    for (auto& v : scene.vfx[1].vertices) v.color[0] = 0.9F;
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "no-bloom", 74), {}, "ordinary surfaces retained a stale afterglow");
}

void check_rejection(Dx12Renderer& renderer)
{
    RenderSnapshot scene;
    const auto rejected = [&](RenderVfxBatch bad) {
        scene.vfx = {std::move(bad)};
        const auto before = renderer.stats().submitted_frames;
        const auto result = renderer.draw(scene, false);
        require(!result && result.error().code == "E_RENDER_VFX" && renderer.stats().submitted_frames == before,
            "invalid VFX packet was submitted");
    };
    auto batch = quad(0.5F, {1, 1, 1, 1});
    auto bad = batch;
    bad.vertices.pop_back();
    rejected(bad);
    bad = batch;
    bad.vertices.back().uv[0] = std::numeric_limits<float>::quiet_NaN();
    rejected(bad);
    bad = batch;
    bad.texture = std::make_shared<RenderTextureMip>(RenderTextureMip{1, 2, {255}});
    rejected(bad);
    bad = batch;
    bad.blend = static_cast<RenderVfxBlend>(42);
    rejected(bad);
    bad = batch;
    bad.soft_distance = -1;
    rejected(bad);
    scene.vfx_lights.resize(max_vfx_lights + 1);
    rejected(batch);
    scene.vfx_lights.clear();
    checked(renderer.resize(159, 145));
    batch.vertices[0].color[0] = 1.01F;
    scene.vfx = {batch};
    checked(renderer.draw(scene, false));
    expect_rgb(pixel(renderer, "recovered"), {255, 255, 255}, "renderer did not recover from failed validation");
}

}

int main()
try {
    auto window = checked(maha::platform::Window::create(L"MachEngine VFX verification", 128, 128, false));
    auto renderer = checked(maha::dx12_test::create_renderer(window.native_handle(), 128, 128, true));
    check_gameplay_slash(renderer);
    check_blending(renderer);
    check_material(renderer);
    check_depth(renderer, false);
    check_depth(renderer, true);
    check_particle_lighting(renderer);
    check_highlights(renderer);
    check_rejection(renderer);
    checked(renderer.wait_idle());
    const auto errors = renderer.validation_errors();
    for (const auto& error : errors) std::cerr << error.message << '\n';
    require(errors.empty(), "D3D12 reported an error");
    std::cout << "VFX frames " << renderer.stats().submitted_frames << " on " << renderer.stats().adapter << '\n';
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
