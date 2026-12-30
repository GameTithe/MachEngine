#include "apps/studio/viewport.hpp"

#include "engine/assets/ready.hpp"
#include "engine/commands/authoring.hpp"
#include "engine/modules/resolver.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using maha::studio::Viewport;
using maha::studio::ViewportEvent;
using Json = nlohmann::json;
constexpr auto actor = "73000000-0000-4000-8000-000000000001";
constexpr auto other = "73000000-0000-4000-8000-000000000010";
constexpr auto obstacle = "73000000-0000-4000-8000-000000000110";
constexpr auto mesh = "73000000-0000-4000-8000-000000000111";

void require(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class Fn>
void expect_rejected(Fn fn)
{
    try {
        fn();
    } catch (const maha::modules::ValidationError&) {
        return;
    }
    throw std::runtime_error("Invalid viewport input was accepted");
}

const Json& find(const Json& list, const char* key, const char* id)
{
    for (const auto& obj : list) if (obj.at(key) == id) return obj;
    throw std::runtime_error("Missing viewport entry " + std::string(id));
}

ImVec2 point(const Json& value) { return {value.at(0).get<float>(), value.at(1).get<float>()}; }

struct Window {
    Window()
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1200, 800};
        io.ConfigInputTrickleEventQueue = false;
        unsigned char* data{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&data, &width, &height);
        io.Fonts->SetTexID(ImTextureID{1});
    }

    ~Window() { ImGui::DestroyContext(); }

    Viewport viewport;
    std::string selected, tool{"select"};
    ImVec2 size{900, 570};

    ViewportEvent frame(ImVec2 mouse = {-1, -1}, int down = -1, bool editable = true)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(mouse.x, mouse.y);
        for (int button = 0; button < 3; ++button) io.AddMouseButtonEvent(button, down == button);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({12, 23});
        ImGui::SetNextWindowSize({1100, 740});
        ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoDecoration);
        auto event = viewport.draw(ImTextureID{2}, size, selected, tool, editable);
        ImGui::End();
        ImGui::Render();
        require(ImGui::GetDrawData()->TotalVtxCount > 20, "Missing scene overlay");
        if (event.selection) selected = *event.selection;
        return event;
    }

    ViewportEvent drag(const char* mode, const char* axis, bool cancel = false)
    {
        tool = mode;
        frame();
        const auto handle = find(viewport.state().at("handles"), "axis", axis);
        require(handle.at("visible"), "Handle must be visible");
        const auto start = point(handle.at("screen"));
        const auto end = start + point(handle.at("direction")) * 47;
        auto press = frame(start, 0);
        require(!press.selection && press.field.empty(), "Gizmo press must not commit");
        auto move = frame(end, 0);
        const auto state = viewport.state();
        require(!move.selection && move.field.empty() && state.at("drag_axis") == axis &&
            !state.at("preview").is_null(), "Gizmo must preview without applying");
        if (cancel) ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
        auto release = frame(end);
        if (cancel) ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
        require(frame().field.empty(), "Gizmo committed more than once");
        return release;
    }
};

void camera_navigation(Window& w, ImVec2 pixel)
{
    auto& viewport = w.viewport;
    auto& io = ImGui::GetIO();
    const auto& eye = viewport.snapshot().lighting.eye_m;
    const auto initial = eye;
    const auto camera = viewport.state().at("camera");
    w.frame(pixel, ImGuiMouseButton_Right);
    w.frame(pixel + ImVec2(20, 30), ImGuiMouseButton_Right);
    w.frame(pixel);
    const auto look = viewport.state().at("camera");
    require(look.at("yaw_deg") != camera.at("yaw_deg") && look.at("pitch_deg") != camera.at("pitch_deg") &&
            std::hypot(eye.x-initial.x, eye.y-initial.y, eye.z-initial.z) < 1e-8,
            "Right-button look must turn around the eye");

    io.AddKeyEvent(ImGuiMod_Alt, true);
    require(!w.frame(pixel, ImGuiMouseButton_Left).selection, "Orbit must not pick an entity");
    w.frame(pixel + ImVec2(20, 30), ImGuiMouseButton_Left);
    w.frame(pixel);
    io.AddKeyEvent(ImGuiMod_Alt, false);
    const auto orbit = viewport.state().at("camera");
    require(orbit.at("target") == look.at("target") && orbit.at("yaw_deg") != look.at("yaw_deg") &&
            w.selected == actor, "Alt-left orbit must preserve the pivot and selection");

    // Align the camera with world +X so lateral and vertical motion are unambiguous.
    viewport.set_camera({{"yaw_deg", 0}, {"pitch_deg", 0}});
    w.frame(pixel, ImGuiMouseButton_Right);
    const auto step = [&](ImGuiKey key) {
        const auto before = eye;
        io.AddKeyEvent(key, true);
        w.frame(pixel, ImGuiMouseButton_Right);
        io.AddKeyEvent(key, false);
        w.frame(pixel, ImGuiMouseButton_Right);
        return maha::kernel::Vec3{eye.x-before.x, eye.y-before.y, eye.z-before.z};
    };
    const auto forward = step(ImGuiKey_W);
    require(forward.x > 0 && step(ImGuiKey_S).x < 0, "W/S must fly forward/backward");
    require(step(ImGuiKey_A).y < 0 && step(ImGuiKey_D).y > 0, "A/D must strafe left/right");
    require(step(ImGuiKey_Q).z < 0 && step(ImGuiKey_E).z > 0, "Q/E must descend/ascend");
    io.AddKeyEvent(ImGuiMod_Shift, true);
    require(step(ImGuiKey_W).x > forward.x, "Shift must accelerate flight");
    io.AddKeyEvent(ImGuiMod_Shift, false);
    io.AddMouseWheelEvent(0, 1);
    w.frame(pixel, ImGuiMouseButton_Right);
    require(step(ImGuiKey_W).x > forward.x && viewport.state().at("camera").at("distance_m") == camera.at("distance_m"),
            "Wheel during flight must change speed without zooming");
    io.AddKeyEvent(ImGuiKey_W, true);
    w.frame(pixel, ImGuiMouseButton_Right);
    const auto moving = viewport.state().at("camera");
    w.frame(pixel);
    w.frame(pixel);
    require(viewport.state().at("camera") == moving, "Releasing the right button must stop flight");
    io.AddKeyEvent(ImGuiKey_W, false);
    w.frame(pixel);
    viewport.reset();
}

void reuse_meshes(const std::filesystem::path& project, const Json& inspected)
{
    namespace fs = std::filesystem;
    struct Scratch {
        fs::path root = fs::temp_directory_path() / ("maha-mesh-" + maha::kernel::Uuid::generate().str());
        Scratch() { require(fs::create_directory(root), "Could not isolate the asset fixture"); }
        ~Scratch() { std::error_code ec; fs::remove_all(root, ec); }
    } scratch;
    const auto& root = scratch.root;
    fs::create_directory(root / ".maha");
    fs::copy(project / ".maha" / "assets", root / ".maha" / "assets",
             fs::copy_options::recursive | fs::copy_options::skip_symlinks);
    Viewport viewport;
    viewport.load(root, inspected);
    const auto draw = [&]() {
        for (const auto& item : viewport.snapshot().mesh_draws)
            if (item.entity && item.entity->str() == actor) return item;
        throw std::runtime_error("Actor mesh missing");
    };
    const auto before = draw();
    const auto& scene = inspected.at("scene");
    const auto& settings = inspected.at("settings");
    const auto repaint = [&]() {
        return maha::commands::edit_scene(root, scene, settings, actor, "color", Json::array({.25,.5,.75,1}));
    };
    auto changed = inspected;
    changed["scene"] = repaint();
    viewport.load(root, changed);
    require(draw().asset == before.asset && draw().tint[0] == .25f, "An ordinary edit must share only mesh data");
    viewport.load(root, inspected);
    require(draw().asset == before.asset && draw().tint == before.tint, "Undo did not restore the original tint");

    // Only damage the disposable copy, even when the test runs on a real project.
    const auto id = find(scene.at("entities"), "id", actor).at("components").at("mesh_renderer").at("asset_id").get<std::string>();
    const auto folder = root / ".maha" / "assets";
    const auto record_path = folder / "records" / (id + ".json");
    const auto record_text = maha::assets::read_file(record_path, maha::assets::max_ready_bytes);
    auto record = Json::parse(record_text);
    const auto object = folder / "objects" / record.at("key").get<std::string>();
    const auto metadata = object / "asset.json";
    const auto pixels = object / "textures.rgba";
    const auto rewrite = [](const auto& path, const std::string& text) {
        const auto time = std::filesystem::last_write_time(path);
        maha::modules::replace_file_atomically(path, text);
        std::filesystem::last_write_time(path, time);
    };
    for (const auto& path : {metadata, pixels, record_path}) {
        const auto original = maha::assets::read_file(path, maha::assets::max_metadata_bytes);
        auto corrupt = original;
        if (corrupt.empty()) corrupt.push_back('!');
        else corrupt.front() ^= 1;
        rewrite(path, corrupt);
        expect_rejected(repaint);
        expect_rejected([&] { viewport.load(root, changed); });
        require(draw().asset == before.asset && draw().tint == before.tint, "Damaged data replaced a working scene");
        rewrite(path, original);
        viewport.load(root, inspected);
    }
    const auto original = maha::assets::read_file(metadata, maha::assets::max_metadata_bytes);
    const auto replacement = original + " ";
    record["asset_sha256"] = maha::modules::sha256(replacement);
    rewrite(metadata, replacement);
    rewrite(record_path, record.dump());
    viewport.load(root, inspected);
    require(draw().asset != before.asset && draw().asset->content_id != before.asset->content_id,
            "A replacement under the same UUID retained old geometry");
    rewrite(metadata, original);
    rewrite(record_path, record_text);
    viewport.load(root, inspected);
    require(draw().asset->content_id == before.asset->content_id, "Original geometry not restored");
}

void run(const std::filesystem::path& root)
{
    auto source = maha::commands::snapshot_project(root);
    auto& inspected = source.document;
    inspected["revision"] = source.revision;
    std::ifstream scene(maha::commands::action_scene(root, inspected), std::ios::binary);
    inspected["scene"] = Json::parse(scene);

    Window w;
    auto& viewport = w.viewport;
    viewport.load(root, inspected);
    reuse_meshes(root, inspected);
    w.frame();
    w.frame();
    const auto initial = viewport.state();
    const auto rect = initial.at("bounds").get<std::array<float,4>>();
    const ImVec2 floor{rect[0]+rect[2]*.58f, rect[1]+rect[3]*.62f};
    const auto drop = viewport.ground_position(floor);
    require(drop && drop->at(2) == 0 && !viewport.ground_position({-1,-1}),
            "A model drop must hit the viewport floor");
    viewport.snap = true;
    const auto snapped = viewport.ground_position(floor);
    require(snapped && snapped->at(0) == std::round(drop->at(0).get<double>() * 2) / 2 &&
            snapped->at(1) == std::round(drop->at(1).get<double>() * 2) / 2,
            "A model drop must use the same half-meter grid as the move tool");
    viewport.snap = false;
    const auto& frame = viewport.snapshot();
    require(!frame.draws.empty() && !frame.mesh_draws.empty() && frame.mesh_draws.front().pose &&
            frame.project_revision == source.revision, "Missing primitive, skinned mesh, or revision");
    require(viewport.shaders().requires_toon || viewport.shaders().requires_ibl, "Missing scene style");
    require(find(initial.at("items"), "id", actor).at("visible") &&
            find(initial.at("items"), "id", other).at("visible"), "Home must frame both actors");
    require(!find(initial.at("items"), "id", actor).contains("pick_screen"), "Unexpected per-frame picking cost");
    viewport.sync(other, "move", true, true);
    require(viewport.state().at("selected") == other && !viewport.state().at("handles").empty(),
        "Selection not synchronized before the next frame");
    viewport.sync(other, "move", true, false);
    const auto hidden = viewport.state(true);
    require(!hidden.at("visible") && hidden.at("handles").empty() &&
        find(hidden.at("items"), "id", actor).at("pick_screen").is_null(), "Hidden scene exposed stale targets");
    const auto pixel = point(find(initial.at("items"), "id", actor).at("center"));
    const auto hit = w.frame(pixel, 0);
    require(hit.selection == actor, "Pick the actor in front of the ground");
    w.frame(pixel);
    const auto camera = initial.at("camera");
    camera_navigation(w, pixel);
    w.frame(pixel, 2);
    w.frame(pixel + ImVec2(12, -15), 2);
    w.frame();
    require(viewport.state().at("camera").at("target") != camera.at("target"), "Middle-button pan failed");
    ImGui::GetIO().AddMouseWheelEvent(0, 1);
    w.frame(pixel);
    require(viewport.state().at("camera").at("distance_m") < camera.at("distance_m"), "Wheel zoom failed");
    viewport.focus(actor);
    require(viewport.state().at("camera").at("distance_m") < camera.at("distance_m"), "Frame selected failed");
    viewport.reset();
    require(viewport.state().at("camera") == camera, "Camera reset failed");
    expect_rejected([&] { viewport.set_camera({{"yaw_deg", 180}, {"distance_m", 0}}); });
    expect_rejected([&] { viewport.set_camera({{"target", {1,2}}}); });
    expect_rejected([&] { viewport.set_camera({{"pitch_deg", -100}}); });
    require(viewport.state().at("camera") == camera, "Invalid camera partially applied");

    const auto original = frame.mesh_draws.front().world.rows;
    viewport.preview(actor, "translation", {-2.0, 0.0, 0.0});
    require(frame.mesh_draws.front().world.rows != original, "No actor preview");
    viewport.cancel_preview();
    require(frame.mesh_draws.front().world.rows == original, "Cancel did not restore actor");
    const auto tint = frame.mesh_draws.front().tint;
    viewport.preview(actor, "color", {0.9, 0.3, 0.2, 1.0});
    require(frame.mesh_draws.front().tint[0] == 0.9f, "No color preview");
    expect_rejected([&] { viewport.preview(actor, "scale", {1, 0, 1}); });
    viewport.cancel_preview();
    require(frame.mesh_draws.front().tint == tint, "Cancel did not restore color");
    viewport.snap = true;
    const auto move = w.drag("move", "x");
    require(move.entity == actor && move.field == "translation" && move.value[0] > -3.25 &&
        std::remainder(move.value[0].get<double>() + 3.25, 0.5) == 0, "Grid snapping failed");
    viewport.cancel_preview();
    const auto scale = w.drag("scale", "z");
    require(scale.field == "scale" && scale.value[2] > 1 && scale.value[0] == 1, "Local scale failed");
    viewport.cancel_preview();
    const auto rotation = w.drag("rotate", "z");
    require(rotation.field == "rotation" && rotation.value[2] > 0 &&
        std::abs(std::hypot(rotation.value[2].get<double>(), rotation.value[3].get<double>()) - 1) < 1e-9,
        "Local rotation failed");
    viewport.cancel_preview();
    require(w.drag("move", "y", true).field.empty() && viewport.state().at("preview").is_null(),
        "Escape must discard the gesture");
    w.frame({}, -1, false);
    require(viewport.state().at("handles").empty(), "Read-only viewport exposed handles");

    viewport.preview(obstacle, "translation", {0, 5.25, 1.15});
    require(find(viewport.state().at("items"), "id", mesh).at("position")[1] == 5.25, "Child failed to follow parent");
    viewport.cancel_preview();
    auto variant = inspected;
    variant["bindings"]["render.style"] = "maha.render.pbr";
    for (auto& entity : variant["scene"]["entities"]) {
        if (entity.at("id") == obstacle) {
            auto& t = entity["components"]["transform"];
            t["translation"] = {0, 0, 1.15};
            t["rotation"] = {0, 0, std::sqrt(0.5), std::sqrt(0.5)};
            t["scale"] = {2.0, 3.0, 1.0};
            entity["components"].erase("collider");
        }
    }
    viewport.load(root, variant);
    require(viewport.shaders().requires_ibl && viewport.snapshot().lighting.ibl, "Missing PBR IBL");
    w.selected = mesh;
    const auto local = w.drag("move", "x");
    require(local.field == "translation" && std::abs(local.value[0].get<double>()) < 1e-9 && local.value[1] < 0,
        "World drag must convert to rotated, non-uniform parent space");
    const auto world = find(viewport.state().at("items"), "id", mesh).at("position");
    require(std::abs(world[0].get<double>() + local.value[1].get<double>() * 3) < 1e-9, "Wrong parent scale");
    viewport.cancel_preview();
    variant["bindings"]["render.style"] = "unknown";
    expect_rejected([&] { viewport.load(root, variant); });
    require(viewport.shaders().requires_ibl && viewport.snapshot().lighting.ibl, "Failed load discarded working scene");

    viewport.load(root, inspected);
    w.tool = "select";
    for (auto size : std::array{ImVec2{900, 570}, ImVec2{410, 690}, ImVec2{1000, 408}}) {
        w.size = size;
        viewport.reset();
        w.frame();
        viewport.set_camera({{"yaw_deg", 64}});
        w.frame();
        for (const auto* id : {actor, other}) {
            const auto item = find(viewport.state(true).at("items"), "id", id);
            require(!item.at("pick_screen").is_null(), "No click target for a visible actor");
            const auto screen = point(item.at("pick_screen"));
            require(w.frame(screen, 0).selection == id, "Observed pixel did not select the advertised actor");
            w.frame(screen);
        }
    }
    auto covered = inspected;
    auto cube = find(covered.at("scene").at("entities"), "id", mesh);
    cube["id"] = maha::kernel::Uuid::generate().str();
    cube["parent"] = nullptr;
    cube["components"]["transform"]["translation"] = {-3.25, 0, 0.9};
    cube["components"]["transform"]["scale"] = {2.5, 2.5, 2.5};
    covered["scene"]["entities"].push_back(cube);
    viewport.load(root, covered);
    viewport.reset();
    w.frame();
    const auto obstructed = find(viewport.state(true).at("items"), "id", actor);
    require(obstructed.at("pick_screen").is_null(), "Occluded actor exposed a false click target");
    require(maha::commands::project_revision(root) == source.revision, "Preview changed the project");
}

}

int wmain(int argc, wchar_t** argv)
{
    try {
        require(argc == 2, "Expected one CLI-created action project directory");
        run(argv[1]);
        std::cout << "Studio viewport passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
