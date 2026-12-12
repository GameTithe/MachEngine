#include "engine/platform/win32/window.hpp"
#include "engine/render/dx12_renderer.hpp"
#include "engine/render/dx12_scene_shaders.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <format>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

using maha::contracts::DrawInstance;
using maha::contracts::RenderSnapshot;
using maha::kernel::Diagnostic;
using maha::kernel::Transform;
using maha::kernel::Vec3;
using maha::platform::Window;
using maha::render::Dx12Renderer;
using Microsoft::WRL::ComPtr;
using Rgb = std::array<unsigned char, 3>;

void require(bool condition, std::string_view text)
{
    if (!condition) throw std::runtime_error(std::string(text));
}

template<typename T>
T checked(maha::kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    return std::move(*result);
}

void checked(maha::kernel::Result<void> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
}

std::pair<unsigned, unsigned> client_size(HWND hwnd)
{
    RECT rectangle{};
    require(GetClientRect(hwnd, &rectangle), "GetClientRect failed");
    return {static_cast<unsigned>(rectangle.right), static_cast<unsigned>(rectangle.bottom)};
}

struct Bitmap {
    unsigned width{};
    unsigned height{};
    std::vector<Rgb> pixels;

    const Rgb& at(unsigned x, unsigned y) const { return pixels.at(y * width + x); }
};

Bitmap read_bmp(const std::filesystem::path& path, unsigned width, unsigned height)
{
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    std::ifstream input(path, std::ios::binary);
    input.read(reinterpret_cast<char*>(&file), sizeof(file));
    input.read(reinterpret_cast<char*>(&info), sizeof(info));
    require(input.good() && file.bfType == 0x4D42 && info.biWidth == static_cast<LONG>(width) &&
            info.biHeight == -static_cast<LONG>(height) && info.biBitCount == 32,
            "capture is not a top-down BGRA32 BMP at the requested size");
    input.seekg(file.bfOffBits);
    Bitmap image{width, height};
    image.pixels.reserve(static_cast<std::size_t>(width) * height);
    for (std::size_t i = 0; i < static_cast<std::size_t>(width) * height; ++i) {
        std::array<unsigned char, 4> bgra{};
        input.read(reinterpret_cast<char*>(bgra.data()), bgra.size());
        require(input.good(), "truncated GPU capture");
        image.pixels.push_back({bgra[2], bgra[1], bgra[0]});
    }
    return image;
}

DrawInstance item(std::string_view mesh, Vec3 position, double scale, const std::array<float, 4>& color)
{
    const auto model = checked(maha::kernel::local_matrix(Transform{position, {}, {scale, scale, scale}}));
    return {std::string(mesh), model, color};
}

RenderSnapshot scene(unsigned width, unsigned height)
{
    RenderSnapshot snapshot;
    const auto view = checked(maha::kernel::look_to_lh({0, 0, 0}, {1, 0, 0}, {0, 0, 1}));
    const auto projection = checked(maha::kernel::perspective_lh(
        maha::kernel::radians_from_degrees(70), static_cast<double>(width) / height, 0.1, 10));
    snapshot.view_projection = view * projection;
    snapshot.draws.push_back(item(maha::contracts::cube_mesh, {2, 0, 0}, 1, {1, 0, 0, 1}));
    snapshot.draws.push_back(item(maha::contracts::triangle_mesh, {3, 0.40, 0}, 3, {0, 1, 0, 1}));
    return snapshot;
}

void verify_orientation(const Bitmap& image)
{
    constexpr Rgb green{0, 255, 0};
    unsigned top = image.height, bottom = 0;
    for (unsigned y = 0; y < image.height; ++y) {
        for (unsigned x = 0; x < image.width; ++x) {
            if (image.at(x, y) == green) {
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    require(top < image.height && bottom > top + 16, "asymmetric triangle did not rasterize");
    const auto span = [&image, green](unsigned y) {
        unsigned first = image.width, last = 0;
        for (unsigned x = 0; x < image.width; ++x) if (image.at(x, y) == green) {
            first = std::min(first, x);
            last = x;
        }
        require(first <= last, "triangle scanline missing");
        return std::pair{first, last};
    };
    const auto apex = span(top + 4);
    const auto base = span(bottom - 9);
    require(apex.second - apex.first < (base.second - base.first) / 2 &&
            apex.first + apex.second < base.first + base.second,
            "triangle's upper-left apex and widened bottom edge have the wrong orientation");
}

void verify_hardware_rendering()
{
    auto window = checked(Window::create(L"MachEngine DX12 hardware smoke", 390, 300, false));
    const auto hwnd = static_cast<HWND>(window.native_handle());
    require(SetWindowPos(hwnd, nullptr, -20000, -20000, 390, 300, SWP_NOACTIVATE | SWP_NOZORDER),
            "failed to position test window");
    const auto [width, height] = client_size(hwnd);

    {
        auto shader_window = checked(Window::create(L"DX12 shader failure", 64, 64, false));
        auto bad_shader = Dx12Renderer::create(shader_window.native_handle(), 64, 64, false, "invalid HLSL");
        require(!bad_shader && bad_shader.error().code == "E_DX12_SHADER" &&
                bad_shader.error().message.find("vertex_main") != std::string::npos,
                "shader compile failure did not produce its distinct diagnostic");
    }

    auto renderer = checked(Dx12Renderer::create(hwnd, width, height, true));
    auto empty = renderer.capture_bmp("dx12-no-frame.bmp");
    require(!empty && empty.error().code == "E_DX12_CAPTURE" && !std::filesystem::exists("dx12-no-frame.bmp"),
            "capture without a rendered frame must not write a file");

    checked(renderer.draw(RenderSnapshot{}, false));
    checked(renderer.capture_bmp("dx12-clear.bmp"));
    const auto clear = read_bmp("dx12-clear.bmp", width, height);
    const auto background = clear.at(0, 0);
    require(background[0] == 18 && (background[1] == 25 || background[1] == 26) &&
            background[2] == 41 && clear.at(width / 2, height / 2) == background,
            "clear did not produce the expected background color");

    auto combined = scene(width, height);
    auto unknown = combined;
    unknown.draws.front().mesh = "builtin.unknown";
    const auto rejected = renderer.draw(unknown, false);
    require(!rejected && rejected.error().code == "E_DX12_MESH" && renderer.stats().submitted_frames == 1,
            "invalid snapshots must not submit a partial frame");
    auto triangle = combined;
    triangle.draws.erase(triangle.draws.begin());
    checked(renderer.draw(triangle, false));
    checked(renderer.capture_bmp("dx12-triangle.bmp"));
    verify_orientation(read_bmp("dx12-triangle.bmp", width, height));

    checked(renderer.draw(combined, false));
    checked(renderer.capture_bmp("dx12-primitives.bmp"));
    const auto front = read_bmp("dx12-primitives.bmp", width, height);
    require(front.at(width / 2, height / 2) == Rgb{255, 0, 0}, "back triangle incorrectly covered the front cube");
    require(std::ranges::count(front.pixels, Rgb{0, 255, 0}) > 100, "triangle is not visible outside the cube");
    std::ranges::reverse(combined.draws);
    checked(renderer.draw(combined, false));
    checked(renderer.capture_bmp("dx12-depth-reversed.bmp"));
    require(front.pixels == read_bmp("dx12-depth-reversed.bmp", width, height).pixels,
            "occlusion depends on primitive submission order");
    std::filesystem::remove("dx12-depth-reversed.bmp");

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    bool suspended_once = false;
    bool resized_once = false;
    const auto update_window = [&] {
        checked(window.pump());
        for (const auto& event : window.take_events()) {
            if (event.kind != maha::platform::EventKind::resized) continue;
            if (IsIconic(hwnd)) {
                checked(renderer.resize(0, 0));
                suspended_once = renderer.stats().suspended;
            } else if (event.width > 0 && event.height > 0) {
                checked(renderer.resize(event.width, event.height));
                resized_once |= renderer.stats().resize_count > 0;
            }
        }
    };

    for (unsigned i = 0; i < 1000; ++i) {
        if (i == 100) {
            ShowWindow(hwnd, SW_MINIMIZE);
            update_window();
            const auto before = renderer.stats().submitted_frames;
            checked(renderer.draw(combined, false));
            require(suspended_once && renderer.stats().submitted_frames == before,
                    "minimize did not suspend frame submissions");
            ShowWindow(hwnd, SW_RESTORE);
            update_window();
            require(!renderer.stats().suspended, "restore did not resume the renderer");
        } else if (i == 500) {
            require(SetWindowPos(hwnd, nullptr, 0, 0, 458, 344,
                                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE), "resize test HWND failed");
            update_window();
            require(resized_once, "native resize did not resize buffers");
            const auto [resized_width, resized_height] = client_size(hwnd);
            combined = scene(resized_width, resized_height);
        }
        checked(renderer.draw(combined, false));
    }

    checked(renderer.wait_idle());
    const auto [final_width, final_height] = client_size(hwnd);
    checked(renderer.capture_bmp("dx12-resized.bmp"));
    const auto final_frame = read_bmp("dx12-resized.bmp", final_width, final_height);
    require(final_frame.at(final_width / 2, final_height / 2) == Rgb{255, 0, 0},
            "restored and resized frame did not retain correct center depth");
    const auto stats = renderer.stats();
    const auto diagnostics = renderer.validation_errors();
    for (const auto& message : diagnostics) {
        std::cerr << message.code << " " << message.path << ": " << message.message << "\n";
    }
    require(stats.debug_layer && !stats.adapter.empty() && stats.submitted_frames >= 1004
            && stats.completed_fence == stats.signaled_fences && stats.allocator_reuses >= 1000
            && !stats.suspended && stats.resize_count >= 1 && diagnostics.empty(),
            "hardware frames, fence reuse, resize or validation threshold failed");
    std::cout << "adapter=" << stats.adapter << ", frames=" << stats.submitted_frames
              << ", signaled_fences=" << stats.signaled_fences << ", completed_fence=" << stats.completed_fence
              << ", allocator_reuses=" << stats.allocator_reuses << ", resizes=" << stats.resize_count
              << ", ERROR/CORRUPTION=" << diagnostics.size() << ", captures=dx12-primitives.bmp;dx12-resized.bmp\n";
}

ComPtr<ID3D12Device> acquire_renderer_device()
{
    ComPtr<IDXGIFactory6> factory;
    require(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))), "create device loss test factory failed");
    for (UINT index = 0; ; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto result = factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                IID_PPV_ARGS(&adapter));
        if (result == DXGI_ERROR_NOT_FOUND) break;
        require(SUCCEEDED(result), "enumerate device loss test adapters failed");
        DXGI_ADAPTER_DESC1 descriptor{};
        require(SUCCEEDED(adapter->GetDesc1(&descriptor)), "inspect device loss test adapter failed");
        if (descriptor.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        ComPtr<ID3D12Device> device;
        // D3D12 shares one device per adapter in a process. Match the renderer's hardware selection.
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return device;
    }
    throw std::runtime_error("no hardware D3D12 device was available for removal");
}

void verify_device_loss()
{
    auto window = checked(Window::create(L"DX12 device loss", 80, 80, false));
    const auto hwnd = static_cast<HWND>(window.native_handle());
    const auto [width, height] = client_size(hwnd);
    std::string adapter;
    {
        auto renderer = checked(Dx12Renderer::create(hwnd, width, height));
        checked(renderer.draw(RenderSnapshot{}, false));
        checked(renderer.wait_idle());
        adapter = renderer.stats().adapter;
        const auto frames = renderer.stats().submitted_frames;

        const auto device = acquire_renderer_device();
        ComPtr<ID3D12Device5> removable;
        require(SUCCEEDED(device.As(&removable)), "hardware D3D12 device does not expose ID3D12Device5");
        removable->RemoveDevice();
        const auto reason = device->GetDeviceRemovedReason();
        require(FAILED(reason), "D3D12 device remained usable after explicit removal");
        const auto reason_text = std::format("removal reason 0x{:08X}", static_cast<std::uint32_t>(reason));
        const auto lost = renderer.draw(RenderSnapshot{}, false);
        require(!lost && lost.error().code == "E_DX12_DEVICE_REMOVED" && lost.error().message.ends_with(reason_text),
                "device loss did not report a distinct diagnostic with the native reason");
        const auto stopped = renderer.wait_idle();
        require(!stopped && stopped.error().code == lost.error().code && stopped.error().message == lost.error().message &&
                    renderer.stats().submitted_frames == frames,
                "removed device did not keep the session stopped with its original diagnostic");
        std::cout << lost.error().code << ": " << lost.error().message << '\n';
    }

    auto recovered = checked(Dx12Renderer::create(hwnd, width, height));
    checked(recovered.draw(RenderSnapshot{}, false));
    checked(recovered.wait_idle());
    const auto stats = recovered.stats();
    require(stats.adapter == adapter && stats.submitted_frames == 1 && stats.completed_fence == stats.signaled_fences,
            "renderer could not render again on the same adapter after teardown");
}

RenderSnapshot asset_scene(unsigned width, unsigned height)
{
    using namespace maha::contracts;
    auto asset = std::make_shared<RenderAsset>();
    asset->content_id = "fixture.scene-static-and-skinned";
    asset->textures = {
        {true, {{2, 2, {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255}}, {1, 1, {255, 0, 0, 255}}}},
        {true, {{1, 1, {0, 255, 0, 255}}}},
    };
    RenderMaterial red;
    red.base_color_texture = RenderTextureBinding{0, 0};
    red.double_sided = true;
    RenderMaterial green = red;
    green.base_color_texture = RenderTextureBinding{1, 1};
    green.alpha_mask = true;
    asset->materials = {red, green};
    RenderPrimitive triangle;
    triangle.vertices = {{{0, -0.32F, -0.33F}}, {{0, 0.32F, -0.33F}}, {{0, 0, 0.33F}}};
    triangle.indices = {0, 1, 2};
    asset->primitives.push_back(triangle);
    triangle.material = 1;
    triangle.skinned = true;
    for (auto& vertex : triangle.vertices) vertex.weights[0] = 1;
    asset->primitives.push_back(std::move(triangle));
    auto pose = std::make_shared<RenderPose>();
    pose->tick = 10;
    pose->joint_palette.push_back(checked(maha::kernel::local_matrix(Transform{{0, 0.60, 0}})));

    auto snapshot = scene(width, height);
    snapshot.draws.clear();
    snapshot.tick = pose->tick;
    snapshot.mesh_draws = {
        {asset, 0, item("unused", {2, -0.60, 0}, 1, {}).world},
        {asset, 1, item("unused", {2, 0, 0}, 1, {}).world, pose},
    };
    return snapshot;
}

void verify_scene_graph()
{
    using namespace maha::render;
    auto window = checked(Window::create(L"MachEngine DX12 asset graph", 420, 300, false));
    const auto hwnd = static_cast<HWND>(window.native_handle());
    const auto [width, height] = client_size(hwnd);
    auto renderer = checked(Dx12Renderer::create(hwnd, width, height, true));
    const auto graph = scene_render_graph();
    auto snapshot = asset_scene(width, height);
    checked(renderer.draw(snapshot, false));
    checked(renderer.capture_bmp("dx12-asset-scene.bmp"));
    const auto before = read_bmp("dx12-asset-scene.bmp", width, height);
    unsigned red_pixels{}, right_green_pixels{};
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const auto [red, green, blue] = before.at(x, y);
            if (x < width / 2 && red > 80 && green < 10 && blue < 10) ++red_pixels;
            if (x > width / 2 && green > 80 && red < 10 && blue < 10) ++right_green_pixels;
        }
    }
    require(red_pixels > 100 && right_green_pixels > 100, "Textured static and GPU-skinned geometry did not reach their expected screen regions");

    const auto serial = renderer.stats().pipeline_generation;
    auto bad_graph = graph;
    bad_graph.passes[0].after.push_back("present");
    const auto cycle = renderer.install_scene_pipeline(bad_graph);
    require(!cycle && cycle.error().code == "E_RENDER_GRAPH_CYCLE", "Scene accepted a cyclic pipeline candidate");
    const auto failed_compile = renderer.install_scene_pipeline(graph, "invalid shader");
    require(!failed_compile && failed_compile.error().code == "E_DX12_SHADER", "Scene accepted a shader compile failure");
    std::string wrong_layout(scene_shader);
    wrong_layout.replace(wrong_layout.find("row_major"), sizeof("row_major") - 1, "column_major");
    const auto failed_layout = renderer.install_scene_pipeline(graph, wrong_layout);
    require(!failed_layout && failed_layout.error().code == "E_DX12_SHADER_LAYOUT", "Scene accepted a transposed layout candidate");
    auto excessive = snapshot;
    excessive.mesh_draws.resize(257, snapshot.mesh_draws.front());
    const auto failed_capacity = renderer.draw(excessive, false);
    require(!failed_capacity && failed_capacity.error().code == "E_RENDER_DESCRIPTORS", "Scene accepted a descriptor overflow");
    auto stale = snapshot;
    ++stale.tick;
    const auto failed_pose = renderer.draw(stale, false);
    require(!failed_pose && failed_pose.error().code == "E_RENDER_PALETTE", "Scene accepted a stale pose palette");
    checked(renderer.capture_bmp("dx12-asset-retained.bmp"));
    require(renderer.stats().pipeline_generation == serial
        && read_bmp("dx12-asset-retained.bmp", width, height).pixels == before.pixels,
        "Rejected graph, shader or frame modified the last valid GPU output");
    checked(renderer.draw(snapshot, false));
    checked(renderer.install_scene_pipeline(graph, {}));
    require(renderer.stats().pipeline_generation == serial + 1, "Valid pipeline did not replace active scene generation");

    for (unsigned i = 0; i < 3; ++i) {
        checked(renderer.resize(0, 0));
        const auto frames = renderer.stats().submitted_frames;
        checked(renderer.draw(snapshot, false));
        require(renderer.stats().suspended && renderer.stats().submitted_frames == frames, "Zero extent did not suspend the scene graph");
        require(SetWindowPos(hwnd, nullptr, 0, 0, 440 + i * 16, 320 + i * 12, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE),
            "Resize test window could not change its extent");
        checked(window.pump());
        const auto [w, h] = client_size(hwnd);
        checked(renderer.resize(w, h));
        snapshot = asset_scene(w, h);
        checked(renderer.draw(snapshot, false));
        checked(renderer.draw(snapshot, false));
        checked(renderer.capture_bmp("dx12-asset-resized.bmp"));
        require(!read_bmp("dx12-asset-resized.bmp", w, h).pixels.empty(), "Resized scene output was not readable");
    }
    checked(renderer.wait_idle());
    const auto stats = renderer.stats();
    const auto errors = renderer.validation_errors();
    if (!errors.empty()) throw std::runtime_error(errors.front().message);
    require(stats.scene_frames == 8 && stats.skinned_draws == 8 && stats.resize_count == 3 && stats.debug_layer
        && stats.completed_fence == stats.signaled_fences, "Scene submission, resize or fence evidence is incomplete");
    std::cout << stats.adapter << ", scene_frames=" << stats.scene_frames << ", skinned_draws=" << stats.skinned_draws
              << ", resizes=" << stats.resize_count << ", ERROR/CORRUPTION=" << errors.size()
              << ", static_pixels=" << red_pixels << ", skinned_pixels=" << right_green_pixels << '\n';
}

void verify_skinned_frames()
{
    using namespace maha::contracts;
    using namespace maha::render;
    auto window = checked(Window::create(L"MachEngine DX12 skin tangent frames", 420, 300, false));
    const auto hwnd = static_cast<HWND>(window.native_handle());
    const auto [width, height] = client_size(hwnd);
    auto renderer = checked(Dx12Renderer::create(hwnd, width, height, true));
    std::string visualize(scene_shader);
    visualize.replace(visualize.find("SceneOutput geometry_pixel"), std::string::npos, R"hlsl(
SceneOutput geometry_pixel(Pixel input, bool front : SV_IsFrontFace) {
    bool reflected = tint.x > 0.75;
    bool flattened = tint.x > 0.25 && !reflected;
    float3 expected_normal = flattened ? float3(1, 0, 0)
        : normalize(float3(reflected ? -1 : 1, 2, 0));
    float3 expected_tangent = flattened ? float3(0, -1, 0)
        : normalize(float3(reflected ? -2 : 2, -1, 0));
    float hand = reflected ? -1 : 1;
    float3 normal = normalize(input.normal);
    float3 tangent = normalize(input.tangent.xyz);
    float3 bitangent = cross(normal, tangent) * input.tangent.w;
    bool good = all(isfinite(normal)) && all(isfinite(tangent))
        && dot(normal, expected_normal) > 0.999 && dot(tangent, expected_tangent) > 0.999
        && abs(dot(normal, tangent)) < 0.001 && abs(input.tangent.w - hand) < 0.001
        && dot(bitangent, cross(expected_normal, expected_tangent) * hand) > 0.999;
    SceneOutput output;
    output.hdr = good ? float4(0, 1, 0, 1) : float4(1, 0, 0, 1);
    output.normal = float4(normal, 1);
    return output;
}
)hlsl");
    checked(renderer.install_scene_pipeline(scene_render_graph(), visualize));

    auto asset = std::make_shared<RenderAsset>();
    asset->content_id = "fixture.skin-deformed-tangent-frame";
    RenderMaterial material;
    material.double_sided = true;
    asset->materials = {material};
    RenderPrimitive triangle;
    triangle.vertices = {{{0.38F, -0.38F, -0.36F}}, {{-0.38F, 0.38F, -0.36F}}, {{0, 0, 0.36F}}};
    triangle.indices = {0, 1, 2};
    triangle.skinned = true;
    for (auto& vertex : triangle.vertices) {
        vertex.normal = {0.70710678F, 0.70710678F, 0};
        vertex.tangent = {0.70710678F, -0.70710678F, 0, 1};
        vertex.joints = {0, 1, 0, 0};
        vertex.weights = {0.5F, 0.5F, 0, 0};
    }
    asset->primitives = {std::move(triangle)};
    auto snapshot = scene(width, height);
    snapshot.draws.clear();
    constexpr std::array cases{"nonuniform", "singular", "reflected"};
    constexpr std::array<std::array<double, 2>, 3> joint_scales{{{3, 1}, {1, -1}, {-3, -1}}};
    for (std::size_t i = 0; i < cases.size(); ++i) {
        auto pose = std::make_shared<RenderPose>();
        snapshot.tick = i + 1;
        pose->tick = snapshot.tick;
        for (double scale_x : joint_scales[i]) {
            auto joint = maha::kernel::Mat4::identity();
            joint.rows[0][0] = scale_x;
            pose->joint_palette.push_back(joint);
        }
        snapshot.mesh_draws = {{asset, 0, item("unused", {2, 0, 0}, 1, {}).world, pose,
            {static_cast<float>(i) / 2, 1, 1, 1}}};
        checked(renderer.draw(snapshot, false));
        const auto bmp = std::string("dx12-skinned-frame-") + cases[i] + ".bmp";
        checked(renderer.capture_bmp(bmp));
        const auto image = read_bmp(bmp, width, height);
        const auto green = std::ranges::count_if(image.pixels, [](Rgb pixel) {
            return pixel[0] < 5 && pixel[1] > 150 && pixel[2] < 5;
        });
        const auto red = std::ranges::count_if(image.pixels, [](Rgb pixel) {
            return pixel[0] > 150 && pixel[1] < 5 && pixel[2] < 5;
        });
        require(green > 100 && red == 0, std::string("Incorrect GPU skin normal, tangent or handedness for ") + cases[i]);
        std::cout << cases[i] << ": correct_frame_pixels=" << green << ", rejected_frame_pixels=" << red << '\n';
    }
    checked(renderer.wait_idle());
    const auto errors = renderer.validation_errors();
    if (!errors.empty()) throw std::runtime_error(errors.front().message);
    const auto stats = renderer.stats();
    require(stats.skinned_draws == cases.size() && stats.scene_frames == cases.size(), "Tangent fixture bypassed production GPU skinning");
    std::cout << stats.adapter << ", transformed_tangent_frames=" << stats.skinned_draws
              << ", ERROR/CORRUPTION=" << errors.size() << '\n';
}

}

int main(int argc, char** argv)
try {
    if (argc == 2 && std::string_view(argv[1]) == "--scene-graph") {
        verify_scene_graph();
        verify_skinned_frames();
        return 0;
    }
    verify_hardware_rendering();
    verify_device_loss();
    return 0;
} catch (const std::exception& failure) {
    std::cerr << failure.what() << "\n";
    return 1;
}
