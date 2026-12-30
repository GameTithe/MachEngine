#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "dx12_test.hpp"
#include "apps/studio/compositor.hpp"
#include "apps/studio/preview_assets.hpp"
#include <imgui_impl_dx12.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <type_traits>

namespace {
using namespace maha;
using namespace maha::studio;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Json = nlohmann::json;

void check(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class T> T checked(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + " " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

struct Scratch {
    fs::path directory = fs::temp_directory_path() / ("MachPreview-" + kernel::Uuid::generate().str());
    fs::path image = directory / "image.png", model = directory / "model.glb";
    Scratch() { check(fs::create_directory(directory), "Could not create scratch directory"); }
    ~Scratch()
    {
        std::error_code ec;
        fs::remove(image, ec);
        fs::remove(model, ec);
        fs::remove(directory / "invalid.gltf", ec);
        fs::remove(directory / "link", ec);
        fs::remove(directory, ec);
    }
};

void cpu_test(const fs::path& root)
{
    const auto fixture = root / "tests/fixtures";
    const auto assets = fixture / "assets";
    check(!preview::load_image(assets / "material.png", 256).pixels.mips.empty(), "PNG decode failed");
    check(!preview::load_image(assets / "emissive.jpg", 256).pixels.mips.empty(), "JPEG decode failed");
    const auto glb = preview::load_model(assets / "triangle.glb", 1024);
    const auto gltf = preview::load_model(assets / "triangle.gltf", 1024);
    const auto pose = preview::load_model(fixture / "skinning/pose.glb", 1024);
    check(!glb.vertices.empty() && !glb.textures.empty(), "No geometry or material textures");
    check(gltf.info.triangles == glb.info.triangles && gltf.info.sources.size() > 1, "glTF sources");
    check(pose.info.bones.size() >= 2, "Rigged GLB did not report bones");
    Scratch scratch;
    fs::copy_file(assets / "triangle.glb", scratch.model);
    fs::copy_file(assets / "material.png", scratch.image);
    const auto folder = fs::canonical(scratch.directory);
    std::wstring alias(GetShortPathNameW(folder.c_str(), nullptr, 0), L'\0');
    if (!alias.empty()) {
        const auto length = GetShortPathNameW(folder.c_str(), alias.data(), static_cast<DWORD>(alias.size()));
        check(length && length < alias.size(), "Could not read preview directory short name");
        alias.resize(length);
        const auto model = preview::load_model(fs::path(alias) / "model.glb", 1024);
        const auto image = preview::load_image(fs::path(alias) / "image.png", 256);
        check(model.info.sources.front().file == fs::canonical(scratch.model) &&
              image.source.file == fs::canonical(scratch.image), "Preview alias did not resolve to the same files");
        if (fs::path(alias) != folder) std::cout << "8.3 model and image paths passed" << std::endl;
    }
    auto doc = Json::parse(std::ifstream(assets / "triangle.gltf"));
    const auto invalid = scratch.directory / "invalid.gltf";
    for (const auto uri : {"../outside.bin", "https://example.invalid/cube.bin", "file:///C:/unsafe.bin"}) {
        doc["buffers"][0]["uri"] = uri;
        std::ofstream(invalid) << doc;
        bool rejected{};
        try { (void)preview::load_model(invalid, 512); } catch (const std::exception&) { rejected = true; }
        check(rejected, "Unsafe glTF buffer URI accepted");
    }
    const auto link = scratch.directory / "link";
    if (CreateSymbolicLinkW(link.c_str(), assets.c_str(),
            SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        bool rejected{};
        try { (void)preview::load_image(link / "material.png", 128); } catch (const std::exception&) { rejected = true; }
        check(rejected, "Preview followed linked directory");
    }
    ModelPreview preview;
    const auto before = preview.state();
    for (const auto& bad : {Json{{"mode", "wrong"}}, Json{{"pan", 1}}, Json{{"light", -2}, {"zoom", -2}},
                            Json{{"unsupported", true}}}) {
        bool rejected{};
        try { preview.apply(bad); } catch (const std::exception&) { rejected = true; }
        check(rejected && preview.state() == before, "Invalid controls changed state");
    }
    std::cout << "GLB/glTF, PNG, JPEG, rig and control checks passed" << std::endl;
}

void gpu_test(const fs::path& root, const fs::path& sample, const fs::path& evidence)
{
    constexpr unsigned width = 960, height = 640;
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
        0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(window != nullptr, "No hidden window");
    ImGui::CreateContext();
    struct Context {
        HWND hwnd;
        ~Context() { ImGui::DestroyContext(); DestroyWindow(hwnd); }
    } context{window};
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    if (fs::exists("C:/Windows/Fonts/malgun.ttf"))
        io.FontDefault = io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/malgun.ttf", 16);
    io.DisplaySize = ImVec2(width, height);
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    const bool debug = GetEnvironmentVariableW(L"MAHA_STUDIO_DEBUG", nullptr, 0) > 0;
    auto renderer = checked(maha::dx12_test::create_renderer(window, width, height, debug));
    Compositor compositor;
    checked(renderer.initialize_compositor(compositor));
    struct Drain {
        render::Dx12Renderer& renderer;
        ~Drain() { (void)renderer.wait_idle(); }
    } drain{renderer};
    auto& preview = compositor.preview();
    const auto assets = root / "tests/fixtures/assets";
    const auto skin = root / "tests/fixtures/skinning/pose.glb";
    Scratch scratch;
    fs::copy_file(assets / "triangle.glb", scratch.model);
    fs::copy_file(assets / "material.png", scratch.image);
    auto path = scratch.model;
    bool visible = true, generating{};
    bool images_ready{};
    ImTextureID thumbnail{};
    auto frame = [&](bool capture = false) {
        ImGui_ImplDX12_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("##preview", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
        if (visible) preview.draw(path, generating);
        images_ready = true;
        for (const auto& file : {scratch.image, assets / "emissive.jpg"}) {
            const auto image = preview.image(file);
            if (file == scratch.image) thumbnail = image;
            images_ready &= image != 0 && preview.image_size(file).x > 0;
            if (image && !capture) ImGui::GetForegroundDrawList()->AddImage(image, {0, 0}, {16, 16});
        }
        ImGui::End();
        ImGui::Render();
        compositor.capture_ui = capture;
        checked(renderer.draw({}, false, &compositor));
    };
    auto until = [&](auto ready) {
        const auto end = std::chrono::steady_clock::now() + 45s;
        do {
            frame();
            const auto state = preview.state();
            check(state["error"] == "", state.dump());
            if (ready(state)) return;
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < end);
        throw std::runtime_error("Timed out " + preview.state().dump());
    };
    const auto loaded = [](const Json& s) { return s["loaded"] == true; };
    const auto change = [&](const Json& controls) {
        const auto count = preview.state()["rendered_frames"];
        preview.apply(controls);
        until([&](const Json& state) { return state["rendered_frames"] > count; });
    };
    const auto capture = [&](const char* file) {
        frame(true);
        std::vector<std::byte> pixels;
        read_editor_bmp(renderer, width, height, pixels);
        if (!evidence.empty()) {
            std::ofstream output(evidence / file, std::ios::binary);
            output << encode_png(pixels, width, height, {}, {});
            check(output.good(), "Failed to save evidence");
        }
        BITMAPFILEHEADER header{};
        std::memcpy(&header, pixels.data(), sizeof(header));
        check(header.bfType == 0x4d42 && header.bfOffBits + width * height * 4 <= pixels.size(), "No UI pixels");
        const auto pixel = [&](unsigned x, unsigned y) {
            std::uint32_t value{};
            std::memcpy(&value, pixels.data() + header.bfOffBits + (y * width + x) * 4, 4);
            return value & 0xffffff;
        };
        const auto background = pixel(25, 85);
        std::size_t count{};
        for (unsigned y = 85; y < height - 60; ++y)
            for (unsigned x = 25; x < width - 25; ++x) count += pixel(x, y) != background;
        check(count > 50, "No rendered triangle pixels");
        std::cout << file << " " << count << " non-background pixels" << std::endl;
        return pixels;
    };
    until([&](const Json& s) { return images_ready && loaded(s); });
    check(preview.state()["cached_image_bytes"] > 0, "No thumbnail cache");
    const auto idle = preview.state()["rendered_frames"];
    std::this_thread::sleep_for(20ms);
    frame();
    check(preview.state()["rendered_frames"] == idle, "Idle preview rendered again");

    const auto original = thumbnail;
    fs::copy_file(assets / "material-alternate.png", scratch.image, fs::copy_options::overwrite_existing);
    fs::last_write_time(scratch.image, fs::file_time_type::clock::now() + 1s);
    fs::copy_file(skin, path, fs::copy_options::overwrite_existing);
    until([&](const Json& s) {
        return images_ready && loaded(s) && thumbnail != original && s["rendered_frames"] > idle;
    });
    std::cout << "Same-path model and image refresh passed" << std::endl;
    check(preview.state()["joints"] >= 2, "Missing skin hierarchy");
    change({{"mode", "skeleton"}, {"yaw", 30}, {"pitch", 25}});
    capture("skin.png");
    path = assets / "triangle.gltf";
    until(loaded);
    change({{"mode", "lit"}, {"style", "pbr"}, {"yaw", 35}, {"pitch", 22}});
    const auto pbr = capture("pbr.png");
    change({{"style", "toon"}});
    check(pbr != capture("toon.png"), "Toon had no effect");
    for (const auto mode : {"normal", "texture", "wireframe", "uv"}) {
        change({{"mode", mode}});
        capture((std::string(mode) + ".png").c_str());
    }
    change({{"mode", "lit"}, {"fullscreen", true}, {"light", 45}, {"background", "blue"},
            {"exposure", 1.1}, {"view", "right"}, {"pan", {0.2, 0.3}}, {"zoom", 0.8}});
    change({{"fullscreen", false}, {"view", "reset"}, {"autorotate", true}});
    const auto spinning = preview.state();
    until([&](const Json& s) { return s["yaw"] != spinning["yaw"]; });
    change({{"view", "reset"}});
    check(preview.state()["autorotate"] == false, "Reset should stop rotation");

    io.AddMousePosEvent(470, 230);
    frame();
    io.AddMouseWheelEvent(0, 1);
    frame();
    check(preview.state()["zoom"] > 1, "Wheel zoom");
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    io.AddMousePosEvent(510, 285);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
    check(preview.state()["yaw"] != 0 && preview.state()["pitch"] != 0, "Orbit drag");
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    frame();
    io.AddMousePosEvent(475, 247);
    frame();
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    frame();
    check(preview.state()["pan"][0] != 0, "Pan drag");
    io.AddMousePosEvent(0, 0);
    change({{"view", "reset"}, {"fullscreen", true}});
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
    check(!preview.fullscreen(), "Escape did not restore embedded preview");
    std::cout << "Mouse orbit/pan/wheel and Escape passed" << std::endl;

    generating = true;
    until(loaded);
    const auto reduced = preview.state();
    check(reduced["reduced"] && reduced["width"] <= 480 && reduced["texture_limit"] == 512,
          "GPU generation budget not applied");
    generating = false;
    until(loaded);
    visible = false;
    frame();
    check(!preview.state()["loaded"].get<bool>() && preview.state()["width"] == 0, "Hidden model retained");
    visible = true;
    path = assets / "material.png";
    frame();
    for (int i = 0; i < 100 && preview.state()["error"] == ""; ++i) {
        std::this_thread::sleep_for(5ms);
        frame();
    }
    check(preview.state()["error"] != "", "Wrong model format accepted");
    for (unsigned i = 0; i < 6; ++i) {
        path = i % 2 ? skin : assets / "triangle.glb";
        frame();
    }
    until(loaded);
    if (!sample.empty()) {
        path = sample;
        until(loaded);
        capture("model.png");
        std::cout << preview.state().dump() << std::endl;
        change({{"yaw", 35}, {"pitch", 12}, {"style", "pbr"}});
        capture("model-side.png");
        change({{"mode", "texture"}});
        capture("model-texture.png");
    }
    checked(renderer.wait_idle());
    const auto errors = renderer.validation_errors();
    if (!errors.empty()) throw std::runtime_error(errors[0].message);
    std::cout << "DX12 " << renderer.stats().adapter << ", validation=" << renderer.stats().debug_layer
              << ", " << renderer.stats().submitted_frames << " frames, idle and release OK" << std::endl;
}

}
int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc < 2) throw std::runtime_error("Source root required");
        cpu_test(argv[1]);
        gpu_test(argv[1], argc > 2 ? argv[2] : L"", argc > 3 ? argv[3] : L"");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "model preview: " << e.what() << std::endl;
        return 1;
    }
}
