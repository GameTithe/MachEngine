#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "dx12_test.hpp"
#include "apps/studio/editor.hpp"
#include "engine/commands/project.hpp"
#include "engine/kernel/kernel.hpp"
#include <imgui_impl_dx12.h>

#include <algorithm>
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

void test(bool extension)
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
    auto renderer = checked(maha::dx12_test::create_renderer(window, width, height, debug));
    Compositor compositor;
    checked(renderer.initialize_compositor(compositor));
    struct Drain {
        render::Dx12Renderer& renderer;
        ~Drain() { (void)renderer.wait_idle(); }
    } drain{renderer};
    auto catalog = modules::load_catalog(fs::u8path(MAHA_SOURCE_ROOT) / "modules");
    if (!extension) {
        struct Cancelled {};
        try {
            commands::create_project(root / "Cancelled",preset_file("action.third_person.toon"),catalog,{},[&] {
                check(!fs::exists(root / "Cancelled"),"Project visible before publication");
                throw Cancelled{};
            });
            throw std::runtime_error("A cancelled creation was published");
        } catch (const Cancelled&) {
            check(fs::is_empty(root),"Cancelled project or staging files left in workspace");
        }
    }
    if (extension) {
        // Keep the top-down camera installed, but make its required control unavailable.
        catalog.packages.at("maha.control.top_down").manifest["implementation_status"] = "planned";
        // Contribute an arbitrary additional field without touching the installed package.
        auto& manifest = catalog.packages.at("maha.interaction.switch").manifest;
        manifest["editor"]["fields"]["test_duration"] = {
            {"type", "number"}, {"label", "표시 시간"}, {"group", "조작"}, {"order", 40},
            {"description", "표시 유지 시간"}, {"unit", "s"}, {"default", 2.5},
            {"min", 1}, {"max", 4}, {"step", 0.125}, {"requires_any", {"maha.camera.third_person"}},
            {"disabled_reason", "3인칭만 지원합니다."}};
        modules::validate_document(manifest, modules::DocumentKind::module);
    }
    const auto preferences = root.parent_path() / ("prefs-" + id);
    fs::create_directory(preferences);
    const auto model_path = preferences / "assistant-model.txt";
    std::ofstream(model_path) << "example-test-model";
    std::ofstream(preferences / "models_cache.json") << R"({"models":[
        {"slug":"gpt-6.3-astra","display_name":"GPT-6.3-Astra","visibility":"list",
         "supported_reasoning_levels":[{"effort":"medium"},{"effort":"high"},{"effort":"xhigh"}]},
        {"slug":"gpt-6-luna","display_name":"GPT-6-Luna","visibility":"list",
         "supported_reasoning_levels":[{"effort":"low"},{"effort":"medium"}]},
        {"slug":"secret","visibility":"hide"}]})";
    SetEnvironmentVariableW(L"CODEX_HOME", preferences.c_str());
    SetEnvironmentVariableW(L"MAHA_WIKI_HOME", (preferences / "Wiki").c_str());
    static fs::path attachment;
    static bool paste_text = false;
    auto read_image = []() -> Attachment {
        if (paste_text) return {};
        std::array<DWORD,64*32> pixels{};
        std::fill_n(pixels.begin(),64*16,0x00ffbb22);
        std::fill_n(pixels.begin()+64*16,64*16,0x0022bbff);
        const auto bitmap = CreateBitmap(64,32,1,32,pixels.data());
        auto image = bitmap_image(bitmap);
        DeleteObject(bitmap);
        if (!attachment.empty()) {
            const auto size = fs::file_size(image->file);
            const auto data = GlobalAlloc(GMEM_MOVEABLE,size);
            auto bytes = static_cast<char*>(GlobalLock(data));
            check(bytes && std::ifstream(image->file,std::ios::binary).read(bytes,size),"Cannot read PNG");
            GlobalUnlock(data);
            image = png_image(data);
            GlobalFree(data);
            check(image && image->width==64 && image->height==32,"PNG paste failed");
        }
        attachment = image->file;
        return image;
    };
    Editor editor(window, root, {}, id, theme, renderer, compositor, std::move(catalog), model_path,read_image);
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
    check(fs::is_empty(root), "Startup wrote a default project");
    check(!control("project.open").at("enabled").get<bool>() && control("project.path").at("value") == "",
          "Empty project path accepted");
    frame("startup.png");
    click("project.new");
    click("project.cancel");
    check(!fs::exists(root / "Arena"), "Cancelling creation wrote a project");
    click("project.new");
    io.AddInputCharactersUTF8("Arena");
    frame();
    frame();
    check(control("project.wiki").at("value") && control("wiki.new").at("value") &&
          control("wiki.automatic").at("value") && control("wiki.share").at("value"), "New Wiki defaults missing");
    frame("wiki-local.png");
    click("project.create");
    const auto startup_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!editor.title().starts_with(L"Arena")) {
        check(std::chrono::steady_clock::now() < startup_deadline, "Startup creation did not open Arena");
        frame();
    }
    check(fs::exists(root / "Arena" / "engine.maha.json"), "Studio project does not pin an engine");
#ifdef MAHA_STUDIO_WIKI_AVAILABLE
    while (!fs::exists(root / "Arena" / "Wiki" / "MachStudio" / L"프로젝트 지도.md")) {
        check(std::chrono::steady_clock::now() < startup_deadline, "New local Wiki was not created");
        frame();
    }
#endif
    for (int i = 0; i < 5; ++i) frame();
    check(control("assistant.model").at("value") == "example-test-model", "Legacy model preference lost");
    click("assistant.model");
    frame("models.png");
    io.AddInputCharactersUTF8("astra");
    frame();
    frame();
    click("assistant.model.gpt-6.3-astra");
    click("assistant.effort");
    frame("effort.png");
    click("assistant.effort.high");
    check(control("assistant.effort").at("value") == "high", "Effort selection lost");
    check(control("assistant.model").at("value") == "gpt-6.3-astra", "Model changed with effort");
    std::ifstream preferences_file(model_path);
    std::string saved_model, saved_effort;
    preferences_file >> saved_model >> saved_effort;
    preferences_file.close();
    check(saved_model == "gpt-6.3-astra" && saved_effort == "high", "Model or effort not persisted");
    click("assistant.model");
    click("assistant.model.gpt-6-luna");
    check(control("assistant.effort").at("value") == "", "Unavailable effort survived a model change");
    click("assistant.prompt");
    chord(ImGuiKey_V);
    check(!attachment.empty() && fs::file_size(attachment)>32, "Image paste failed");
    check(control("assistant.send").at("enabled")==false, "Image sent without instructions");
    const auto old_image = attachment;
    chord(ImGuiKey_V);
    check(old_image != attachment && !fs::exists(old_image), "Replaced PNG leaked");
    paste_text = true;
    auto& platform = ImGui::GetPlatformIO();
    const auto original = platform.Platform_GetClipboardTextFn;
    platform.Platform_GetClipboardTextFn = [](ImGuiContext*) { return "Use these colors"; };
    chord(ImGuiKey_V);
    platform.Platform_GetClipboardTextFn = original;
    check(control("assistant.send").at("enabled")==true, "Text paste failed");
    for (int i=0; i<8; ++i) frame();
    frame("paste.png");
    click("assistant.remove_image");
    check(!fs::exists(attachment), "Removed PNG leaked");
    check(control("assistant.send").at("enabled")==true, "Removing image cleared text");
    const auto rect = control("scene.viewport").at("bounds");
    const auto previous_tool = control("scene.viewport").at("value");
    io.AddMousePosEvent(rect[0].get<float>() + rect[2].get<float>() * 0.5f,
                        rect[1].get<float>() + rect[3].get<float>() * 0.5f);
    frame();
    const auto camera_before = editor.snapshot().lighting.eye_m;
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    io.AddKeyEvent(ImGuiKey_E, true);
    frame();
    frame("fly.png");
    check(editor.snapshot().lighting.eye_m.z > camera_before.z, "E did not raise the camera");
    io.AddKeyEvent(ImGuiKey_E, false);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    frame();
    frame();
    check(control("scene.viewport").at("value") == previous_tool, "Flight changed the transform tool");
    click("reset_view");
    chord(ImGuiKey_O);
    check(control("project.open.Arena").at("enabled") == true, "New project missing from workspace");
    click("project.cancel");
    check(editor.title().starts_with(L"Arena"), "Cancelling open switched the project");
    if (extension) {
        chord(ImGuiKey_Comma);
        const auto present = [&] {
            return std::ranges::any_of(editor.controls(), [](const Json& field) { return field.at("id") == "settings.test_duration"; });
        };
        check(!present(), "Inactive package leaked a setting");
        check(control("settings.camera.top_down").at("enabled") == false, "Camera with unavailable control accepted");
        click("settings.roles");
        check(control("settings.roles.aim").at("enabled") == false &&
              control("settings.roles.aim").at("value") == "maha.aim.camera_ray",
              "Unavailable top-down profile contributed its aim provider");
        click("settings.roles.control");
        check(std::ranges::none_of(editor.controls(), [](const Json& item) {
            return item.at("id") == "settings.roles.control.top_down.top_down";
        }), "Unavailable control was offered");
        click("settings.roles.control.look.first_person");
        click("settings.roles.cancel");
        check(control("settings.camera.third_person").at("value") == true, "Cancel changed camera");
        click("settings.interaction_enabled");
        const auto field = [&] { return control("settings.test_duration"); };
        check(field().at("owner") == "maha.interaction.switch" && field().at("value") == 2.5, "Default not read");
        click("settings.test_duration", 7);
        check(field().at("value") == 3.375, "Drag rounded the module step to " + field().at("value").dump());
        frame("fractional.png");
        click("reset.test_duration");
        check(field().at("value") == 2.5, "Could not reset the fractional value");
        click("settings.test_duration", 48);
        check(field().at("value") == 4, "Contributed range was ignored");
        click("settings.camera.first_person");
        check(field().at("enabled") == false && field().at("disabled_reason") == "3인칭만 지원합니다.",
              "Contributed dependency was ignored");
        click("settings.camera.third_person");
        check(field().at("enabled") == true && field().at("value") == 4, "Dependency change lost the field value");
        click("settings.interaction_enabled");
        check(!present(), "Removing an optional package left its setting visible");
        chord(ImGuiKey_Z);
        check(field().at("value") == 4, "Reactivating a package lost its settings");
        click("reset.test_duration");
        check(field().at("value") == 2.5, "Reset ignored the contributed default");
        frame("extension.png");
        checked(renderer.wait_idle());
        check(renderer.validation_errors().empty(), "DX12 validation failed");
        return;
    }
    click("asset.reimport.options");
    check(!control("asset.source").at("value").get<std::string>().empty(), "Missing reimport source");
    check(control("asset.target").at("value").is_string() && control("asset.apply").at("enabled") == true,
          "Asset import controls are clipped");
    frame("asset-settings.png");
    click("asset.close");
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
    click("project.roles");
    check(control("project.roles.apply").at("enabled") == false &&
          control("project.roles.movement").at("enabled") == false &&
          control("project.roles.movement").at("value") == "maha.move.character" &&
          control("project.roles.movement").contains("disabled_reason"), "Wizard advertised unsupported movement");
    click("project.roles.control");
    click("project.roles.control.look.first_person");
    check(control("project.roles.apply").at("hide_local_head") == true &&
          control("project.roles.aim").at("value") == "maha.aim.camera_ray" &&
          !control("project.roles.apply").contains("command"), "Wizard preview did not follow the control binding");
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frame();
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frame();
    choices("project", "top_down", "pbr");
    click("project.roles");
    check(control("project.roles.apply").at("enabled") == false, "Dismissed role preview leaked into the wizard");
    click("project.roles.control");
    click("project.roles.control.look.first_person");
    click("project.roles.apply");
    choices("project", "first_person", "pbr");
    click("project.roles");
    click("project.roles.aim");
    click("project.roles.aim.cursor_ground.top_down");
    check(control("project.roles.control").at("value") == "maha.control.top_down", "Aim did not update control");
    click("project.roles.apply");
    choices("project", "top_down", "pbr");
    frame("wizard.png");
#ifdef MAHA_STUDIO_WIKI_AVAILABLE
    const auto book = root / "Design" / "TestWorld";
    fs::create_directories(book);
    {
        std::ofstream plan(book / "Plan.md",std::ios::binary);
        plan << "# TestWorld\n\n- [ ] 저녁 조명에서도 검의 궤적이 보인다\n";
        for (int n = 2; n <= 61; ++n) plan << "- [ ] 전투 체감 확인 " << n << "\n";
        plan << "- [ ] 공격력 10\n";
    }
    click("wiki.existing");
    check(!control("wiki.share").at("value").get<bool>() && !control("project.create").at("enabled").get<bool>(),
          "Existing design was shared by default or accepted without a path");
    click("wiki.directory");
    io.AddInputCharactersUTF8(utf8(book).c_str());
    frame();
    frame();
    frame("wiki-existing.png");
#endif
    click("project.create");
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (!editor.title().starts_with(L"TestWorld")) {
        check(std::chrono::steady_clock::now() < deadline, "New project did not open");
        frame();
    }
#ifdef MAHA_STUDIO_WIKI_AVAILABLE
    while (!fs::exists(book / "MachStudio" / L"프로젝트 지도.md")) {
        check(std::chrono::steady_clock::now() < deadline, "Existing Wiki was not connected");
        frame();
    }
    check(!fs::exists(root / "TestWorld" / "Wiki"), "Duplicate local Wiki created");
    click("assistant.wiki");
    const auto wait_for = [&](const char* key) {
        for (;;) {
            for (const auto& c : editor.controls())
                if (c.at("id") == key && c.at("visible") == true && c.at("enabled") == true) return;
            check(std::chrono::steady_clock::now() < deadline, std::string("Missing Wiki control ") + key);
            frame();
        }
    };
    wait_for("wiki.source.1");
    click("wiki.more");
    wait_for("wiki.source.41");
    click("wiki.prev");
    wait_for("wiki.source.1");
    click("wiki.filter.match");
    wait_for("wiki.source.62");
    click("wiki.filter.review");
    check(control("wiki.filter.review").at("value") == true,"Audit filter did not select its group");
    frame("wiki-filter.png");
    click("wiki.source.1");
    wait_for("wiki.full");
    frame("wiki-source.png");
    click("wiki.full");
    wait_for("wiki.map");
    click("wiki.map");
    wait_for("wiki.history");
    frame("wiki-map.png");
    click("wiki.expand");
    wait_for("wiki.history");
    frame("wiki-expanded.png");
    click("wiki.collapse");
    wait_for("wiki.history");
#endif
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
    click("settings.roles");
    click("settings.roles.aim");
    check(control("settings.roles.aim.camera_ray.first_person").at("label") !=
          control("settings.roles.aim.camera_ray.third_person").at("label"), "Ambiguous camera for common aim");
    click("settings.roles.aim.camera_ray.third_person");
    const auto& apply = control("settings.roles.apply");
    check(apply.at("command") == Json{{"op","profile"},{"preset","action.third_person.pbr"}} &&
          apply.at("bindings").at("control.player") == "maha.control.orbit" &&
          apply.at("hide_local_head") == false && editor.title().starts_with(L"TestWorld"),
          "Role preview edited the project or selected the wrong profile");
    frame("role-preview.png");
    click("settings.roles.apply");
    choices("settings", "third_person", "pbr");
    chord(ImGuiKey_Z);
    choices("settings", "top_down", "pbr");
    const auto hover = control("settings.camera.first_person").at("bounds").get<std::array<float, 4>>();
    io.AddMousePosEvent(hover[0] + hover[2] / 2, hover[1] + hover[3] / 2);
    frame();
    frame("preview.png");
    check(control("settings.camera.first_person").at("hide_local_head") == true &&
          control("settings.camera.first_person").at("bindings").at("control.player") == "maha.control.look",
          "Camera preview omitted the local head or control change");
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

    const auto field = [&](const std::string& key) -> const Json& { return control("settings." + key); };
    const auto value = [&](const std::string& key) { return field(key).at("value"); };
    const auto disabled = [&](const std::string& id) {
        const auto& item = control(id);
        check(item.at("enabled") == false && !item.value("disabled_reason", "").empty(),
              id + " should be disabled with a reason");
    };
    const auto no_distance = [&] {
        for (const auto& item : editor.controls())
            check(item.at("id") != "settings.camera_distance", "Third-person distance leaked into another camera");
    };
    const auto choose = [&](const std::string& key, const std::string& option) {
        click("settings." + key);
        click("settings." + key + "." + option);
        check(value(key) == option, "Failed to select " + key + " = " + option);
    };
    const auto toggle = [&](const std::string& key) {
        const bool before = value(key).get<bool>();
        click("settings." + key);
        check(value(key) == !before, "Toggle did not change " + key);
    };

    no_distance();
    disabled("settings.rotation_speed");
    click("settings.camera.first_person");
    no_distance();
    check(field("rotation_speed").at("enabled") == true, "First person cannot adjust rotation speed");
    click("settings.camera.third_person");
    choices("settings", "third_person", "pbr");
    click("hierarchy." + project.at("settings").at("combat").at("actors").at(0).at("id").get<std::string>());
    check(value("camera_distance") == 4.0 && value("rotation_speed") == 1.0, "Wrong camera defaults");
    check(value("movement_mode") == "wasd" && value("aim_mode") == "auto", "Wrong control defaults");
    check(value("combat_enabled") == true && value("navigation_enabled") == true &&
          field("damage").at("enabled") == true && control("combat.damage").at("enabled") == true,
          "Wrong gameplay defaults");
    frame("fields.png");
    click("settings.camera_distance", 20.f);
    click("settings.rotation_speed", 20.f);
    check(value("camera_distance").get<double>() > 4 && value("rotation_speed").get<double>() > 1,
          "Camera drags did not update both fields");
    choose("movement_mode", "arrows");
    choose("aim_mode", "movement");
    toggle("navigation_enabled");
    toggle("interaction_enabled");
    toggle("combat_enabled");
    disabled("settings.damage");
    disabled("combat.damage");
    io.AddMousePosEvent(2,2);
    frame();
    frame("changed.png");
    chord(ImGuiKey_Z);
    check(value("combat_enabled") == true && field("damage").at("enabled") == true &&
          control("combat.damage").at("enabled") == true && value("navigation_enabled") == false,
          "Combat undo changed another module or left damage disabled");
    chord(ImGuiKey_Y);
    check(value("combat_enabled") == false, "Combat redo failed");
    disabled("settings.damage");
    disabled("combat.damage");

    toggle("combat_enabled");
    toggle("interaction_enabled");
    toggle("navigation_enabled");
    choose("aim_mode", "auto");
    choose("movement_mode", "wasd");
    click("reset.rotation_speed");
    click("reset.camera_distance");
    check(value("camera_distance") == 4.0 && value("rotation_speed") == 1.0, "Camera defaults were not restored");
    click("settings.camera.top_down");
    choices("settings", "top_down", "pbr");
    check(editor.title().starts_with(L"TestWorld"), "Restoring optional defaults left a dirty project");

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
    theme.apply(1.f);
    editor.reset_layout();
    frame();
    frame();
    chord(ImGuiKey_N);
    io.AddInputCharactersUTF8("Configured");
    frame();
    // A wrapped project path changes the auto-sized modal's position on the next frame.
    frame();
    click("project.details");
    check(control("project.camera_distance").at("value") == 4.0, "Missing wizard metadata");
    click("project.camera_distance", 20.f);
    const auto distance = control("project.camera_distance").at("value");
    check(distance.get<double>() > 4.0, "Wizard distance was not applied");
    click("project.movement_mode");
    click("project.movement_mode.arrows");
    const auto previous_order = control("project.details").at("activation_order");
    click("project.interaction_enabled");
    const auto next_order = control("project.details").at("activation_order");
    check(next_order.size() == previous_order.size() + 1 &&
          std::ranges::find(next_order, "maha.interaction.switch") != next_order.end(), "Stale wizard module graph");
    click("project.combat_enabled");
    check(control("project.damage").at("enabled") == false, "Wizard ignored combat dependency");
    check(control("project.create").at("bounds")[1].get<float>() + 30.f <= height,
          "Expanded wizard clipped its create action");
    io.AddMousePosEvent(2, 2);
    frame();
    frame("configured.png");
    click("project.create");
    const auto configured_deadline = std::chrono::steady_clock::now() + 30s;
    while (!editor.title().starts_with(L"Configured")) {
        check(std::chrono::steady_clock::now() < configured_deadline, "Configured project did not open");
        frame();
    }
    const auto configured = Json::parse(std::ifstream(root / "Configured" / "project.maha.json"));
    const auto& prefs = configured.at("settings").at("module_settings");
    check(prefs.at("camera_distance") == distance && prefs.at("movement_mode") == "arrows" &&
          prefs.at("combat_enabled") == false && !prefs.contains("interaction_enabled"), "Wizard lost settings");
    check(std::ranges::any_of(configured.at("modules"), [](const Json& item) {
        return item.at("id") == "maha.interaction.switch";
    }), "Wizard did not activate the optional module");
    click("profile");
    check(value("movement_mode") == "arrows" && value("interaction_enabled") == true &&
        value("combat_enabled") == false && value("camera_distance") == distance, "Creation and settings disagree");
    chord(ImGuiKey_N);
    if (control("project.details").at("value") == false) click("project.details");
    check(control("project.camera_distance").at("value") == 4.0 &&
          control("project.interaction_enabled").at("value") == false, "Wizard leaked previous choices");
    click("project.cancel");
    chord(ImGuiKey_O);
    click("project.path");
    io.AddInputCharactersUTF8(utf8(root / "Arena" / "project.maha.json").c_str());
    frame();
    click("project.open");
    const auto open_deadline = std::chrono::steady_clock::now() + 30s;
    while (!editor.title().starts_with(L"Arena")) {
        check(std::chrono::steady_clock::now() < open_deadline, "Cannot switch by manifest path");
        frame();
    }
    checked(renderer.wait_idle());
    check(renderer.validation_errors().empty(), "DX12 validation failed");
}
}

int main(int argc, char** argv)
{
    try {
        test(argc == 2 && std::string_view(argv[1]) == "--extension");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
