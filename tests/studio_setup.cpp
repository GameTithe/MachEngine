#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "apps/studio/editor.hpp"
#include "engine/kernel/kernel.hpp"
#include <imgui_impl_dx12.h>

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace maha;
using namespace maha::studio;
using namespace std::chrono_literals;

void check(bool ok, const std::string& detail)
{
    if (!ok) throw std::runtime_error(detail);
}

template<class T> T checked(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + "  " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

void test()
{
    const auto id = kernel::Uuid::generate().str();
    const auto root = fs::current_path() / ("setup-" + id.substr(0, 8));
    check(fs::create_directory(root), "Cannot create Studio test workspace");
    std::cout << "Studio setup evidence " << root << std::endl;
    const bool debug = GetEnvironmentVariableW(L"MAHA_STUDIO_DEBUG", nullptr, 0) > 0;
    constexpr unsigned width = 1600, height = 1000;
    const auto window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
        0, 0, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(window != nullptr, "Cannot create hidden Studio test window");
    ImGui::CreateContext();
    struct Context {
        HWND window;
        ~Context() { ImGui::DestroyContext(); DestroyWindow(window); }
    } context{window};
    // Feed only this ImGui context. There is no desktop input backend in the test.
    auto& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(width, height);
    Theme theme;
    theme.apply(1.f);
    auto renderer = checked(render::Dx12Renderer::create(window, width, height, debug));
    Compositor compositor;
    checked(renderer.initialize_compositor(compositor));
    struct Drain {
        render::Dx12Renderer& renderer;
        ~Drain() { (void)renderer.wait_idle(); }
    } drain{renderer};
    Editor editor(window, root, {}, id, theme, renderer, compositor);
    auto frame = [&](const char* capture = nullptr) {
        editor.update(false);
        ImGui_ImplDX12_NewFrame();
        ImGui::NewFrame();
        editor.draw();
        ImGui::Render();
        compositor.capture_ui = debug && capture;
        checked(renderer.draw(editor.snapshot(), true, &compositor));
        editor.after_present(width, height);
        if (compositor.capture_ui) {
            std::vector<std::byte> pixels;
            read_editor_bmp(renderer, width, height, pixels);
            std::ofstream file(root / capture, std::ios::binary);
            file << encode_png(pixels, width, height, {}, {});
            check(file.good(), "Could not write Studio screenshot");
        }
    };
    auto control = [&](const std::string& name) -> const Json& {
        for (const auto& item : editor.controls())
            if (item.at("id") == name && item.at("visible") == true) return item;
        throw std::runtime_error("Missing visible control " + name);
    };
    auto chord = [&](ImGuiKey key) {
        for (bool down : {true, false}) {
            io.AddKeyEvent(ImGuiMod_Ctrl, down);
            io.AddKeyEvent(key, down);
            frame();
        }
        frame();
        frame();
    };
    auto click = [&](const std::string& name, float drag = 0.f) {
        check(control(name).at("enabled") == true, "Control disabled " + name);
        const auto rect = control(name).at("bounds").get<std::array<float, 4>>();
        const auto x = rect[0] + rect[2] / 2, y = rect[1] + rect[3] / 2;
        io.AddMousePosEvent(x, y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        if (drag) {
            io.AddMousePosEvent(x + drag, y);
            frame();
        }
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();
        frame();
    };

    for (int i = 0; i < 5; ++i) frame();
    chord(ImGuiKey_N);
    check(control("project.create").at("enabled") == false, "Empty name accepted");
    io.AddInputCharactersUTF8("CON");
    frame();
    check(control("project.name").at("value") == "CON" && control("project.create").at("enabled") == false,
          "Reserved name accepted or name field unfocused");
    click("project.cancel");
    check(editor.title().starts_with(L"Arena"), "Cancel changed project");
    chord(ImGuiKey_N);
    check(control("project.name").at("value") == "", "Stale name after cancel");
    io.AddInputCharactersUTF8("TestWorld");
    frame();
    click("project.camera.top_down");
    click("project.style.pbr");
    frame("wizard.png");
    click("project.create");
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (!editor.title().starts_with(L"TestWorld")) {
        check(std::chrono::steady_clock::now() < deadline, "New project did not open");
        frame();
    }
    std::ifstream file(root / "TestWorld" / "project.maha.json");
    const auto project = Json::parse(file);
    const auto& bindings = project.at("bindings");
    check(project.at("preset").at("id") == "action.top_down.pbr" &&
          bindings.at("camera.primary") == "maha.camera.top_down" &&
          bindings.at("control.player") == "maha.control.top_down" &&
          bindings.at("aim.player") == "maha.aim.cursor_ground" &&
          bindings.at("render.style") == "maha.render.pbr", "Wizard produced the wrong module selection");
    click("profile");
    frame("modules.png");
    const auto hover = control("action.first_person.toon").at("bounds").get<std::array<float, 4>>();
    io.AddMousePosEvent(hover[0] + hover[2] / 2, hover[1] + hover[3] / 2);
    frame();
    frame("preview.png");
    check(editor.title().starts_with(L"TestWorld"), "Preview edited the project");
    const auto speed = [&] { return control("settings.movement_speed").at("value").get<double>(); };
    const auto initial = speed();
    click("settings.movement_speed", 30.f);
    check(speed() > initial && editor.title().starts_with(L"* "), "Speed drag did not edit draft");
    chord(ImGuiKey_Z);
    check(speed() == initial && editor.title().starts_with(L"TestWorld"), "Undo did not restore clean settings");
    chord(ImGuiKey_Y);
    check(speed() > initial, "Redo did not reapply speed");
    click("reset.movement_speed");
    check(speed() == initial && editor.title().starts_with(L"TestWorld"), "Reset failed");
    checked(renderer.wait_idle());
    check(renderer.validation_errors().empty(), "DX12 validation failed");
}
}

int main()
{
    try {
        test();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
