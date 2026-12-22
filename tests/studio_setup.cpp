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
    auto choices = [&](const std::string& panel, const std::string& camera, const std::string& style) {
        const auto option = [&](const std::string& suffix, const std::string& next_camera, const std::string& next_style) {
            const auto name = panel + "." + suffix;
            const auto& item = control(name);
            const bool selected = camera == next_camera && style == next_style;
            check(item.at("value") == selected, "Incorrect selection for " + name);
            if (panel == "project") return;
            if (selected) {
                check(!item.contains("command"), "Reselecting would reload " + name);
            } else {
                const auto preset = "action." + next_camera + "." + next_style;
                check(item.at("enabled") == true && item.at("command") == Json{{"op","profile"},{"preset",preset}},
                      name + " should select " + preset);
            }
        };
        for (const std::string key : {"toon", "pbr"}) option("style." + key, camera, key);
        for (const std::string key : {"first_person", "third_person", "top_down"}) option("camera." + key, key, style);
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
    choices("project", "third_person", "toon");
    click("project.camera.top_down");
    choices("project", "top_down", "toon");
    click("project.style.pbr");
    choices("project", "top_down", "pbr");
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
    choices("settings", "top_down", "pbr");
    frame("modules.png");
    const auto hover = control("settings.camera.first_person").at("bounds").get<std::array<float, 4>>();
    io.AddMousePosEvent(hover[0] + hover[2] / 2, hover[1] + hover[3] / 2);
    frame();
    frame("preview.png");
    check(editor.title().starts_with(L"TestWorld"), "Preview edited the project");
    click("settings.style.toon");
    choices("settings", "top_down", "toon");
    click("settings.camera.first_person");
    choices("settings", "first_person", "toon");
    if (control("settings.camera.first_person").at("enabled") == true) click("settings.camera.first_person");
    chord(ImGuiKey_Z);
    choices("settings", "top_down", "toon");
    chord(ImGuiKey_Y);
    choices("settings", "first_person", "toon");

    click("toolbar.style");
    frame("toolbar.png");
    click("toolbar.style.pbr");
    choices("settings", "first_person", "pbr");
    click("toolbar.camera");
    click("toolbar.camera.third_person");
    choices("settings", "third_person", "pbr");
    click("settings.style.toon");
    choices("settings", "third_person", "toon");
    click("settings.style.pbr");
    click("settings.camera.top_down");
    choices("settings", "top_down", "pbr");
    check(editor.title().starts_with(L"TestWorld"), "Returning to the original choices left the project dirty");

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
    theme.apply(1.5f);
    editor.reset_layout();
    frame();
    frame();
    click("profile");
    choices("settings", "top_down", "pbr");
    const auto right = [&](const char* id) {
        const auto& bounds = control(id).at("bounds");
        return bounds[0].get<float>() + bounds[2].get<float>();
    };
    check(right("stop") <= control("toolbar.style").at("bounds")[0].get<float>() &&
          right("toolbar.style") <= control("toolbar.camera").at("bounds")[0].get<float>() &&
          right("toolbar.camera") <= control("profile").at("bounds")[0].get<float>() &&
          right("build") <= width, "Compact toolbar overlaps or exceeds the viewport");
    frame("compact.png");
    theme.apply(1.75f);
    editor.reset_layout();
    frame();
    frame();
    check(right("stop") <= control("toolbar.style").at("bounds")[0].get<float>() &&
          right("toolbar.camera") <= control("profile").at("bounds")[0].get<float>(),
          "Short camera and render menus overlap controls");
    chord(ImGuiKey_Comma);
    choices("settings", "top_down", "pbr");
    frame("toolbar-compact.png");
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
