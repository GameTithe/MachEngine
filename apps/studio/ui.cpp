#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include "style.hpp"
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace maha::studio {
namespace ui {
void icon(Glyph glyph, ImVec2 c, ImU32 rgba, float size)
{
    auto& draw = *ImGui::GetWindowDrawList();
    const auto r = size * 0.5f, t = std::max(1.35f, size * .085f);
    auto p = [=](float x, float y) { return ImVec2(c.x + r * x, c.y + r * y); };
    auto l = [&](float x, float y, float u, float v) { draw.AddLine(p(x,y), p(u,v), rgba, t); };
    auto rect = [&](float x, float y, float u, float v) { draw.AddRectFilled(p(x,y), p(u,v), rgba, 1.5f); };
    auto circle = [&](float radius) { draw.AddCircle(c, radius * r, rgba, 24, t); };
    switch (glyph) {
    case Glyph::play: draw.AddTriangleFilled(p(-.55f,-.85f), p(.85f,0), p(-.55f,.85f), rgba); break;
    case Glyph::pause: rect(-.68f,-.78f,-.19f,.78f); rect(.19f,-.78f,.68f,.78f); break;
    case Glyph::step: draw.AddTriangleFilled(p(-.8f,-.8f),p(.3f,0),p(-.8f,.8f),rgba); rect(.52f,-.8f,.77f,.8f); break;
    case Glyph::stop: rect(-.72f,-.72f,.72f,.72f); break;
    case Glyph::plus: l(-.75f,0,.75f,0); l(0,-.75f,0,.75f); break;
    case Glyph::cross: l(-.55f,-.55f,.55f,.55f); l(.55f,-.55f,-.55f,.55f); break;
    case Glyph::save:
        draw.AddRect(p(-.8f,-.82f),p(.8f,.82f),rgba,2,t);
        l(-.36f,-.8f,-.36f,-.22f); l(-.36f,-.22f,.34f,-.22f); l(.34f,-.22f,.34f,-.8f);
        l(-.4f,.8f,-.4f,.27f); l(-.4f,.27f,.4f,.27f); l(.4f,.27f,.4f,.8f); break;
    case Glyph::undo:
    case Glyph::redo: {
        float s = glyph == Glyph::undo ? 1.f : -1.f;
        l(-.9f*s,-.24f,-.35f*s,-.8f); l(-.9f*s,-.24f,-.35f*s,.3f);
        l(-.85f*s,-.24f,.3f*s,-.24f);
        draw.AddBezierCubic(p(.3f*s,-.24f),p(1*s,-.24f),p(1*s,.72f),p(.3f*s,.72f),rgba,t);
        l(.3f*s,.72f,-.06f*s,.72f); break;
    }
    case Glyph::select:
        draw.AddTriangleFilled(p(-.67f,-.92f),p(.83f,.1f),p(-.32f,.72f),rgba);
        l(0,.15f,.43f,.86f); break;
    case Glyph::move:
        l(-.96f,0,.96f,0); l(0,-.96f,0,.96f);
        for (auto d : {-1.f,1.f}) {
            l(.96f*d,0,.64f*d,.27f); l(.96f*d,0,.64f*d,-.27f);
            l(0,.96f*d,.27f,.64f*d); l(0,.96f*d,-.27f,.64f*d);
        } break;
    case Glyph::reload:
    case Glyph::rotate:
        draw.PathArcTo(c, r*.78f, -1.5f, 3.85f, 24);
        draw.PathStroke(rgba,t);
        l(-.6f,-.55f,-.65f,-.05f); l(-.6f,-.55f,-.12f,-.43f); break;
    case Glyph::scale:
        draw.AddRect(p(-.79f,-.1f),p(.1f,.79f),rgba,1,t);
        l(.12f,-.11f,.83f,-.82f); l(.83f,-.82f,.25f,-.82f); l(.83f,-.82f,.83f,-.24f); break;
    case Glyph::grid:
        for (auto d : {-.75f,0.f,.75f}) { l(-.75f,d,.75f,d); l(d,-.75f,d,.75f); } break;
    case Glyph::magnet:
        draw.PathArcTo(c, r*.63f, 0, IM_PI, 18); draw.PathStroke(rgba,t*2.0f);
        for (auto d : {-.63f,.63f}) { l(d,0,d,-.39f); l(d,-.65f,d,-.86f); } break;
    case Glyph::target: circle(.7f); l(0,-1,0,-.47f); l(0,1,0,.47f); l(-1,0,-.47f,0); l(1,0,.47f,0); break;
    case Glyph::arrow: l(-.6f,0,.65f,0); l(.65f,0,.1f,-.6f); l(.65f,0,.1f,.6f); break;
    case Glyph::sparkle:
        for (auto d : {-1.f,1.f}) {
            draw.AddTriangleFilled(p(0,d),p(-.34f,0),p(.34f,0),rgba);
            draw.AddTriangleFilled(p(d,0),p(0,-.34f),p(0,.34f),rgba);
        }
        l(.64f,-.63f,.99f,-.63f); l(.82f,-.81f,.82f,-.45f); break;
    case Glyph::camera: draw.AddRect(p(-.86f,-.49f),p(.25f,.49f),rgba,2,t);
        draw.AddTriangle(p(.26f,0),p(.88f,-.5f),p(.88f,.5f),rgba,t); break;
    case Glyph::diamond: draw.AddQuad(p(0,-.85f),p(.77f,0),p(0,.85f),p(-.77f,0),rgba,t); break;
    case Glyph::group: circle(.72f); draw.AddCircleFilled(c,r*.24f,rgba); break;
    case Glyph::folder:
        draw.AddRect(p(-.9f,-.46f),p(.9f,.65f),rgba,1,t); l(-.86f,-.74f,-.2f,-.74f); break;
    case Glyph::file:
        draw.AddRect(p(-.6f,-.85f),p(.6f,.85f),rgba,1,t); l(-.3f,-.24f,.3f,-.24f); l(-.3f,.18f,.3f,.18f); break;
    case Glyph::list: for (auto y : {-.55f,0.f,.55f}) { l(-.8f,y,-.68f,y); l(-.32f,y,.8f,y); } break;
    case Glyph::settings:
        for (float d : {-1.f, 1.f}) {
            const auto x = d*.32f, y = d*.45f;
            l(-.87f,y,x-.24f,y); l(x+.24f,y,.87f,y);
            draw.AddCircle(p(x,y),.24f*r,rgba,12,t);
        }
        break;
    case Glyph::build:
    case Glyph::cube:
        for (auto d : {-.8f,.8f}) {
            l(0,-.94f,d,-.47f); l(d,-.47f,d,.46f); l(d,.46f,0,.92f); l(d,-.47f,0,0);
        }
        l(0,0,0,.92f); break;
    default: break;
    }
}

void badge(const char* label, ImU32 rgba)
{
    auto start = ImGui::GetCursorScreenPos();
    const auto size = ImGui::CalcTextSize(label) + ImVec2(16,6);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(start, start + size, (rgba & 0x00ffffff) | 0x20000000, 5);
    draw->AddText(start + ImVec2(8,3), rgba, label);
    ImGui::Dummy(size);
}
}
using namespace ui;

void Theme::apply(float dpi)
{
    scale = dpi;
    auto& io = ImGui::GetIO();
    if (!regular) {
        auto font = [&](const char* latin, const char* korean) {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 2;
            auto* base = fs::exists(latin) ? io.Fonts->AddFontFromFileTTF(latin, 16, &cfg) : io.Fonts->AddFontDefault();
            cfg.MergeMode = true;
            if (fs::exists(korean)) io.Fonts->AddFontFromFileTTF(korean, 16, &cfg);
            else if (fs::exists("C:/Windows/Fonts/gulim.ttc")) io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/gulim.ttc", 16, &cfg);
            return base;
        };
        regular = font("C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/malgun.ttf");
        bold = font("C:/Windows/Fonts/seguisb.ttf", "C:/Windows/Fonts/malgunbd.ttf");
        mono = font("C:/Windows/Fonts/consola.ttf", "C:/Windows/Fonts/malgun.ttf");
        io.FontDefault = regular;
    }
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle{};
    style.FontSizeBase = 16;
    style.FontScaleDpi = dpi;
    style.WindowPadding = {12, 11};
    style.FramePadding = {9, 6};
    style.ItemSpacing = {7, 6};
    style.ItemInnerSpacing = {5, 5};
    style.FrameRounding = 5;
    style.PopupRounding = 7;
    style.ChildRounding = 6;
    style.TabRounding = 4;
    style.WindowRounding = 5;
    style.TabBarBorderSize = 0;
    style.TabBarOverlineSize = 2;
    style.DockingSeparatorSize = 4;
    style.GrabRounding = 4;
    style.ScrollbarSize = 11;
    style.IndentSpacing = 17;
    style.WindowBorderSize = 1;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    auto& col = style.Colors;
    col[ImGuiCol_Text] = color(ink);
    col[ImGuiCol_TextDisabled] = color(muted);
    col[ImGuiCol_WindowBg] = color(surface);
    col[ImGuiCol_PopupBg] = color(IM_COL32(37,43,54,255));
    col[ImGuiCol_ChildBg] = {0,0,0,0};
    col[ImGuiCol_Border] = color(line);
    col[ImGuiCol_MenuBarBg] = col[ImGuiCol_TitleBg] = col[ImGuiCol_TitleBgActive] = color(top);
    col[ImGuiCol_FrameBg] = color(inset);
    col[ImGuiCol_Tab] = col[ImGuiCol_TabDimmed] = color(top);
    col[ImGuiCol_TabSelected] = col[ImGuiCol_TabDimmedSelected] = color(surface);
    col[ImGuiCol_TabSelectedOverline] = color(accent);
    col[ImGuiCol_TabDimmedSelectedOverline] = color(IM_COL32(76, 96, 117, 255));
    col[ImGuiCol_Button] = color(IM_COL32(48,55,68,255));
    col[ImGuiCol_TabHovered] = col[ImGuiCol_ButtonHovered] = col[ImGuiCol_FrameBgHovered] = color(IM_COL32(57,68,83,255));
    col[ImGuiCol_Header] = color(IM_COL32(36,76,79,255));
    col[ImGuiCol_HeaderHovered] = color(IM_COL32(48,61,74,255));
    col[ImGuiCol_ButtonActive] = col[ImGuiCol_HeaderActive] = col[ImGuiCol_FrameBgActive] = color(IM_COL32(41,91,91,255));
    col[ImGuiCol_Separator] = color(line);
    col[ImGuiCol_CheckMark] = col[ImGuiCol_SliderGrab] = col[ImGuiCol_SliderGrabActive] =
        col[ImGuiCol_SeparatorActive] = col[ImGuiCol_SeparatorHovered] = col[ImGuiCol_NavCursor] = color(accent);
    col[ImGuiCol_DockingEmptyBg] = color(IM_COL32(14,18,24,255));
    col[ImGuiCol_DockingPreview] = col[ImGuiCol_TextSelectedBg] = color(IM_COL32(72,216,198,90));
    col[ImGuiCol_ScrollbarBg] = {0,0,0,0};
    col[ImGuiCol_ScrollbarGrab] = color(IM_COL32(65,75,91,255));
    style.ScaleAllSizes(dpi);
}

void Editor::record(std::string id, std::string label, bool enabled, Json command, Json value, std::string_view kind)
{
    const auto min = ImGui::GetItemRectMin(), size = ImGui::GetItemRectSize();
    Json node{{"id", std::move(id)}, {"label", std::move(label)}, {"kind", kind}, {"panel", current_panel_},
        {"enabled", enabled}, {"visible", ImGui::IsItemVisible()}, {"focused", ImGui::IsItemFocused()},
        {"active", ImGui::IsItemActive()}, {"bounds", {min.x, min.y, size.x, size.y}}};
    if (command.is_object()) node["command"] = std::move(command);
    if (!value.is_null()) node["value"] = std::move(value);
    controls_.push_back(std::move(node));
}

bool Editor::button(const char* id, const char* label, Glyph glyph, bool enabled, Json command, bool active,
                    float width, const char* tip)
{
    const auto s = theme_.scale, h = std::round(29*s);
    const auto text = ImGui::CalcTextSize(label);
    const auto pad = glyph == Glyph::none ? 0.f : label[0] ? 23*s : 16*s;
    const auto w = width ? width*s : std::max(31*s, text.x + pad + 17*s);
    ImGui::PushID(id);
    ImGui::BeginDisabled(!enabled);
    auto origin = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::InvisibleButton("##button", {w,h}, ImGuiButtonFlags_EnableNav);
    auto& draw = *ImGui::GetWindowDrawList();
    const auto over = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    const auto background = active ? (over ? IM_COL32(96,228,206,255) : accent) :
        held ? IM_COL32(52,73,83,255) : over ? IM_COL32(65,76,94,255) : IM_COL32(44,51,63,255);
    auto fg = !enabled ? IM_COL32(103,115,133,255) : active ? IM_COL32(13,42,43,255) :
        glyph == Glyph::stop ? red : ink;
    draw.AddRectFilled(origin, origin + ImVec2(w,h), enabled ? background : IM_COL32(37,43,53,255), 5*s);
    float x = origin.x + (w - text.x - pad)/2;
    if (glyph != Glyph::none) ui::icon(glyph, {x + 8*s,origin.y + h/2}, fg, 16*s);
    if (label[0]) draw.AddText(ImVec2(x + pad, origin.y + (h - text.y)/2), fg, label);
    ImGui::EndDisabled();
    record(id, tip ? tip : label, enabled, command);
    if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tip);
    if (pressed && command.is_object()) submit(std::move(command));
    ImGui::PopID();
    return pressed;
}

namespace {
constexpr auto bar_flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking;

void divider(float s)
{
    ImGui::SameLine(0,12*s);
    const auto p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(p + ImVec2(0,4*s),p + ImVec2(0,25*s),line);
    ImGui::Dummy({1,29*s});
    ImGui::SameLine(0,12*s);
}

std::optional<fs::path> choose_folder(HWND owner, const wchar_t* title = L"project.maha.json이 있는 프로젝트 폴더 선택")
{
    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    const auto check = [](HRESULT hr) {
        if (FAILED(hr)) throw std::runtime_error("폴더 선택 창을 열 수 없습니다. 경로를 직접 입력하세요.");
    };
    check(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)));
    check(dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR));
    check(dialog->SetTitle(title));
    const auto result = dialog->Show(owner);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return std::nullopt;
    check(result);
    Microsoft::WRL::ComPtr<IShellItem> item;
    check(dialog->GetResult(&item));
    PWSTR name{};
    check(item->GetDisplayName(SIGDN_FILESYSPATH, &name));
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> guard(name, CoTaskMemFree);
    return fs::path(name);
}
}

void Editor::wiki_browse(WikiOptions& options)
{
    try {
        if (auto folder = choose_folder(static_cast<HWND>(window_), L"이 게임의 기획서만 들어 있는 폴더 선택"))
            options.directory = utf8(*folder);
    } catch (const std::exception& e) { log(e.what(), "E_WIKI_FOLDER"); }
}

void Editor::project_browser()
{
    const auto s = theme_.scale;
    const bool available = can_edit() && !unsaved() && !assistant_.valid();
    ImGui::SeparatorText("기존 프로젝트 열기");
    tint(muted, "프로젝트 폴더 또는 project.maha.json의 전체 경로를 입력하세요.");
    ImGui::SetNextItemWidth(-1);
    ImGui::BeginDisabled(!available);
    const auto enter = ImGui::InputTextWithHint("##path", "C:\\Projects\\MyGame", &open_path_, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited()) open_error_.clear();
    ImGui::EndDisabled();
    record("project.path", "프로젝트 경로", available, {}, open_path_, "text");
    if (button("project.browse", "폴더 찾기", Glyph::folder, available)) {
        try {
            if (auto folder = choose_folder(static_cast<HWND>(window_))) {
                open_path_ = utf8(*folder);
                open_error_.clear();
            }
        } catch (const std::exception& e) { open_error_ = e.what(); }
    }
    ImGui::SameLine();
    const bool valid = available && !open_path_.empty();
    const auto connect = [&](const std::string& path) {
        submit({{"op","open_project"},{"path",path}});
        if (!document_.root.empty()) ImGui::CloseCurrentPopup();
    };
    if (button("project.open", "프로젝트 열기", Glyph::arrow, valid, {}, true) || (enter && valid)) {
        if (fs::u8path(open_path_).is_absolute()) connect(open_path_);
        else open_error_ = "드라이브를 포함한 전체 경로를 입력하세요.";
    }
    if (!open_error_.empty()) {
        ImGui::PushTextWrapPos(0);
        tint(red, open_error_);
        ImGui::PopTextWrapPos();
    }
    gap(8*s);
    ImGui::SeparatorText("작업 폴더");
    if (button("project.scan", "", Glyph::reload, available, {}, false, 0, "목록 새로 고침")) scan_projects();
    ImGui::SameLine();
    if (button("project.workspace", "폴더 변경", Glyph::folder, available)) {
        try {
            if (auto folder = choose_folder(static_cast<HWND>(window_), L"게임을 만들 작업 폴더 선택")) {
                workspace_ = *folder;
                scan_projects();
                touch();
            }
        } catch (const std::exception& e) { open_error_ = e.what(); }
    }
    const auto previous = fs::u8path(MAHA_SOURCE_ROOT) / "out" / "projects";
    std::error_code ec;
    if (workspace_.filename() == L"MachProjects" && fs::is_directory(previous, ec)) {
        ImGui::SameLine();
        if (button("project.legacy", "이전 프로젝트", Glyph::folder, available, {}, false, 0, "이전 out/projects 폴더 보기")) {
            workspace_ = previous;
            scan_projects();
            touch();
        }
    }
    ImGui::SameLine();
    ImGui::PushTextWrapPos(0);
    tint(muted, utf8(workspace_));
    ImGui::PopTextWrapPos();
    if (ImGui::BeginChild("##projects", {0, 134*s}, ImGuiChildFlags_Borders)) {
        if (projects_.empty()) tint(muted, "이 폴더에 프로젝트가 없습니다.");
        for (const auto& path : projects_) {
            const auto id = "project.open." + utf8(path.filename());
            if (button(id.c_str(), utf8(path.filename()).c_str(), Glyph::folder, available))
                connect(utf8(path));
        }
    }
    ImGui::EndChild();
}

void Editor::startup()
{
    current_panel_ = "startup";
    const auto s = theme_.scale;
    auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Always, {.5f,.5f});
    ImGui::SetNextWindowSize({std::min(610*s, view->Size.x * .96f), std::min(525*s, view->Size.y * .94f)});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24*s, 20*s});
    ImGui::Begin("##startup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleVar();
    ImGui::PushFont(theme_.bold, 24);
    tint(aqua, "MachStudio");
    ImGui::PopFont();
    gap(4*s);
    if (button("project.new", "새 프로젝트", Glyph::plus, !busy(), {}, true) ||
        (!busy() && !popup() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_N))) pending_new_ = true;
    ImGui::SameLine();
    if (busy()) {
        tint(amber, job_.at("op") == "create" ? "프로젝트 생성 중" : "프로젝트 여는 중");
        if (cancellable()) {
            ImGui::SameLine();
            button("cancel_job","취소",Glyph::cross,true,{{"op","cancel_job"},{"id",job_.at("id")}});
        }
    } else tint(muted, "렌더, 카메라와 게임 설정을 선택해 시작합니다.");
    gap(8*s);
    project_browser();
    ImGui::End();
}

void Editor::toolbar()
{
    current_panel_ = "toolbar";
    const auto s = theme_.scale;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, top);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14*s, 10*s});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    const bool open = ImGui::BeginViewportSideBar("##toolbar", ImGui::GetMainViewport(), ImGuiDir_Up, 50*s, bar_flags);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (open) {
        const auto width = ImGui::GetWindowWidth();
        const bool compact = width < 1260*s;
        auto* dl = ImGui::GetWindowDrawList();
        auto p = ImGui::GetCursorScreenPos();
        auto v = [&](float x, float y) { return p + ImVec2(x*s,y*s); };
        dl->AddQuadFilled(v(0,24),v(0,6),v(6,10),v(6,24),accent);
        dl->AddQuadFilled(v(0,6),v(6,6),v(15,15),v(12,21),aqua);
        dl->AddQuadFilled(v(12,12),v(19,5),v(25,5),v(15,16),accent);
        dl->AddQuadFilled(v(19,11),v(25,5),v(25,24),v(19,24),accent);
        ImGui::Dummy({25*s,29*s});
        if (!compact) {
            ImGui::SameLine(0,8*s);
            ImGui::PushFont(theme_.bold, 19);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("MachStudio");
            ImGui::PopFont();
        }
        divider(s);
        auto name = document_.saved.at("name").get<std::string>();
        if (ImGui::CalcTextSize(name.c_str()).x > 128*s) name = "프로젝트";
        if (button("project", name.c_str(), Glyph::folder, true, {}, false, 0, "프로젝트 열기 · 새 프로젝트")) {
            scan_projects();
            ImGui::OpenPopup("project-menu");
        }
        if (ImGui::BeginPopup("project-menu")) {
            const bool available = can_edit() && !dirty_ && !assistant_.valid();
            if (ImGui::MenuItem("새 프로젝트", "Ctrl+N", false, available)) pending_new_ = true;
            if (ImGui::MenuItem("기존 프로젝트 열기", "Ctrl+O", false, available)) pending_open_ = true;
            if (ImGui::MenuItem("프로젝트 설정", "Ctrl+,")) submit({{"op","panel"},{"panel","modules"},{"visible",true}});
            if (native_game() && ImGui::MenuItem("Windows 내보내기", nullptr, false, available))
                submit({{"op","export_game"}});
            if (ImGui::MenuItem("프로젝트 Wiki")) submit({{"op","panel"},{"panel","wiki"},{"visible",true}});
            if (ImGui::MenuItem("디스크에서 다시 읽기", "Ctrl+Shift+R", false, available)) submit({{"op","refresh"}});
            if (unsaved()) tint(amber,"전환하기 전에 저장하세요.");
            ImGui::SeparatorText("프로젝트");
            for (const auto& path : projects_) {
                if (ImGui::MenuItem(utf8(path.filename()).c_str(), nullptr, path == document_.root, available))
                    submit({{"op","open_project"},{"path",utf8(path)}});
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (button("windows","창", Glyph::list, true, {}, false, 0, "패널과 레이아웃")) ImGui::OpenPopup("panels");
        if (ImGui::BeginPopup("panels")) {
            for (auto& item : panels_) {
                if (ImGui::MenuItem(item.label, nullptr, item.open)) {
                    submit({{"op", "panel"}, {"panel", item.id}, {"visible", !item.open || !item.visible}});
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem("기본 배치로 초기화")) reset_layout_ = true;
            ImGui::EndPopup();
        }
        divider(s);
        button("save",compact ? "" : "저장",Glyph::save,(can_edit() && dirty_) || (native_game() && script_changed_ && !busy()),
            {{"op","save"}},false,0,"저장  Ctrl+S");
        ImGui::SameLine();
        button("undo","",Glyph::undo,can_edit() && document_.can_undo(),{{"op","undo"}},false,0,"실행 취소  Ctrl+Z");
        ImGui::SameLine(0,4*s);
        button("redo","",Glyph::redo,can_edit() && document_.can_redo(),{{"op","redo"}},false,0,"다시 실행  Ctrl+Y");
        auto next = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
        ImGui::SameLine(std::max(next + 22*s, width*.5f - 104*s));
        const bool paused = runtime_.at("mode") == "paused";
        const bool active = play_.active() && !busy();
        const bool playing = runtime_.at("mode") == "playing";
        button("play", paused ? "계속" : "플레이",Glyph::play,can_edit() || (paused && !busy()),
            {{"op", paused ? "resume" : "play"}},true,91,paused ? "계속  F5" : "저장 후 플레이  F5");
        ImGui::SameLine(0,4*s);
        button("pause","",Glyph::pause,playing && !busy(),{{"op","pause"}},false,34,"일시정지  F6");
        ImGui::SameLine(0,4*s);
        button("step","",Glyph::step,paused && !busy(),{{"op","step"}},false,34,"한 틱 실행  F7");
        ImGui::SameLine(0,4*s);
        button("stop","",Glyph::stop,active,{{"op","stop"}},false,34,"정지  Shift+F5");
        const auto remaining = (width - ImGui::GetItemRectMax().x + ImGui::GetWindowPos().x) / s;
        if (native_game() && remaining > 155) {
            const bool full = remaining > 360, build = remaining > 260;
            ImGui::SameLine(width - (full ? 348 : build ? 246 : 157)*s);
            button("profile",full ? "프로젝트 설정" : "",Glyph::settings,true,
                {{"op","panel"},{"panel","modules"},{"visible",true}},false,full ? 133 : 36,"프로젝트 설정  Ctrl+,");
            if (cancellable() || build) {
                ImGui::SameLine(0,7*s);
                if (cancellable())
                    button("cancel_job","취소",Glyph::cross,true,{{"op","cancel_job"},{"id",job_.at("id")}},false,75);
                else button("build","빌드",Glyph::build,can_edit(),{{"op","build"}},false,75,"개발용 게임 빌드");
            }
            if (build || !cancellable()) {
                ImGui::SameLine(0,7*s);
                button("export_game","내보내기",Glyph::folder,can_edit() && !dirty_,{{"op","export_game"}},
                       false,104,dirty_ ? "내보내기 전에 먼저 저장하세요  Ctrl+S" : "Windows 실행 파일과 ZIP 만들기");
            }
        } else if (remaining > 96) {
            const bool full = remaining >= 416, dropdowns = remaining >= 330;
            const bool settings = remaining >= 154;
            ImGui::SameLine(width - (full ? 402 : dropdowns ? 318 : settings ? 140 : 92)*s);
            if (dropdowns) {
                module_choices(ChoiceArea::toolbar, !full);
                ImGui::SameLine(0,8*s);
            }
            if (settings) {
                button("profile","",Glyph::settings,true,{{"op","panel"},{"panel","modules"},{"visible",true}},
                       false,38,"프로젝트 설정  Ctrl+,");
                ImGui::SameLine(0,10*s);
            }
            if (cancellable())
                button("cancel_job","취소",Glyph::cross,true,{{"op","cancel_job"},{"id",job_.at("id")}},false,78,
                    "현재 단계가 끝나면 새 결과를 반영하지 않고 취소합니다.");
            else button("build","빌드",Glyph::build,can_edit(),{{"op","build"}},false,78,"개발용 Player 빌드");
        }
    }
    ImGui::End();
}

void Editor::statusbar()
{
    current_panel_ = "status";
    const auto s = theme_.scale;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, top);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {14*s, 6*s});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    const bool open = ImGui::BeginViewportSideBar("##status", ImGui::GetMainViewport(), ImGuiDir_Down, 29*s, bar_flags);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (open) {
        const auto width = ImGui::GetWindowWidth();
        const bool error = !events_.empty() && events_.back().at("code") != "";
        const auto fg = error ? red : busy() || unsaved() ? amber : accent;
        const auto origin = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddCircleFilled(origin + ImVec2(5*s,8*s), 3.5f*s, fg);
        ImGui::Dummy({11*s,16*s});
        ImGui::SameLine();
        std::string status;
        if (asset_refresh_.valid()) {
            status = "에셋 목록 갱신 중";
        } else if (busy()) {
            const auto sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_).count();
            status = std::format("{}   ·   {}   {}초", job_.at("op").get<std::string>(), job_.at("detail").get<std::string>(), sec);
        } else if (error) status = events_.back().at("code").get<std::string>() + "  " + events_.back().at("message").get<std::string>();
        else status = std::format("{}   ·   r{}   ·   객체 {}개", play_.active() ? "실행 중" : unsaved() ? "저장 전 변경" : "저장됨",
            revision(), draft().scene.at("entities").size());
        const auto stats = renderer_.stats();
        auto right = std::format("DX12    {}      /      {:.0f} FPS      /      AI  ·  {}",
            stats.adapter, ImGui::GetIO().Framerate, pipe_id_);
        const auto rx = width - ImGui::CalcTextSize(right.c_str()).x - 15*s;
        ImGui::PushClipRect(origin, {ImGui::GetWindowPos().x + rx - 10*s,origin.y + 22*s}, true);
        tint(fg,status);
        if (ImGui::IsItemClicked()) submit({{"op","panel"},{"panel","console"},{"visible",true}});
        ImGui::PopClipRect();
        ImGui::SameLine(rx);
        tint(muted,right);
    }
    ImGui::End();
}

void Editor::dockspace()
{
    auto* viewport = ImGui::GetMainViewport();
    auto* vp = static_cast<ImGuiViewportP*>(viewport);
    const auto origin = vp->GetBuildWorkRect().Min;
    const auto size = vp->GetBuildWorkRect().GetSize();
    ImGui::SetNextWindowPos(origin);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0,0});
    ImGui::Begin("##MachStudio.Dock", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar(3);
    const auto id = ImGui::GetID("Studio");
    if (reset_layout_ || !ImGui::DockBuilderGetNode(id)) {
        ImGui::DockBuilderRemoveNode(id);
        ImGui::DockBuilderAddNode(id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(id, size);
        auto center = id;
        const auto inspector = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right,
            std::clamp(380.f * theme_.scale / size.x, .222f, .30f), nullptr, &center);
        const auto lower = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, .285f, nullptr, &center);
        const auto left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, .225f, nullptr, &center);
        auto right = inspector;
        const auto ai = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, .355f, nullptr, &right);
        for (auto& p : panels_) p.open = true;
        ImGui::DockBuilderDockWindow(panel("scene").title, center);
        ImGui::DockBuilderDockWindow(panel("hierarchy").title, left);
        ImGui::DockBuilderDockWindow(panel("inspector").title, right);
        ImGui::DockBuilderDockWindow(panel("assistant").title, ai);
        for (auto tab : {"assets","modules","script","console","history","character","vfx","wiki"})
            ImGui::DockBuilderDockWindow(panel(tab).title, lower);
        ImGui::DockBuilderFinish(id);
        reset_layout_ = false;
    }
    ImGui::DockSpace(id);
    ImGui::End();
}

void Editor::shortcuts()
{
    if (native_game() && script_changed_ && !popup() && !busy() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) {
        submit({{"op","save"}});
        return;
    }
    if (ImGui::GetIO().WantTextInput || modifying_ || popup() || ImGui::IsAnyItemActive() ||
        ImGui::IsMouseDown(ImGuiMouseButton_Right)) return;
    const auto pressed = [](ImGuiKeyChord chord) { return ImGui::IsKeyChordPressed(chord); };
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_Comma)) submit({{"op","panel"},{"panel","modules"},{"visible",true}});
    if (play_.active()) {
        if (busy()) return;
        if (pressed(ImGuiMod_Shift | ImGuiKey_F5)) submit({{"op","stop"}});
        else if (pressed(ImGuiKey_F6) && !play_.paused()) submit({{"op","pause"}});
        else if (pressed(ImGuiKey_F5) && play_.paused()) submit({{"op","resume"}});
        else if (pressed(ImGuiKey_F7) && play_.paused()) submit({{"op","step"}});
        return;
    }
    if (!can_edit()) return;
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_N) && !dirty_ && !assistant_.valid()) pending_new_ = true;
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_O) && !dirty_ && !assistant_.valid()) pending_open_ = true;
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_S) && dirty_) submit({{"op","save"}});
    if (pressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_R) && !dirty_) submit({{"op","refresh"}});
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_Z) && document_.can_undo()) submit({{"op","undo"}});
    if ((pressed(ImGuiMod_Ctrl | ImGuiKey_Y) || pressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) &&
        document_.can_redo()) submit({{"op","redo"}});
    if (pressed(ImGuiKey_F5)) submit({{"op","play"}});
    if (pressed(ImGuiKey_Escape)) submit({{"op","select"},{"entity",nullptr}});
    if (pressed(ImGuiKey_F) && selection()) submit({{"op","focus"},{"entity",selected()}});
    if (pressed(ImGuiMod_Ctrl | ImGuiKey_D) && selection() && selection()->at("components").contains("mesh_renderer"))
        submit({{"op","scene"},{"field","duplicate"},{"entity",selected()}});
    if (pressed(ImGuiKey_Delete) && selection()) submit_edit("delete",true);
    if (pressed(ImGuiKey_Q)) submit({{"op","tool"},{"tool","select"}});
    if (pressed(ImGuiKey_W)) submit({{"op","tool"},{"tool","move"}});
    if (pressed(ImGuiKey_E)) submit({{"op","tool"},{"tool","rotate"}});
    if (pressed(ImGuiKey_R)) submit({{"op","tool"},{"tool","scale"}});
}

void Editor::dialog()
{
    current_panel_ = "modal";
    auto center = ImGui::GetMainViewport()->GetCenter();
    project_setup();
    if (native_game()) native_dialog();
    if (pending_open_) {
        pending_open_ = false;
        scan_projects();
        open_path_.clear();
        open_error_.clear();
        ImGui::OpenPopup("프로젝트 열기");
    }
    auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {.5f,.5f});
    ImGui::SetNextWindowSize({std::min(580*theme_.scale, view->Size.x * .96f), std::min(480*theme_.scale, view->Size.y * .94f)});
    if (ImGui::BeginPopupModal("프로젝트 열기", nullptr, ImGuiWindowFlags_NoResize)) {
        project_browser();
        if (button("project.cancel","취소",Glyph::none) || ImGui::Shortcut(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (close_requested_) {
        ImGui::OpenPopup("MachStudio 종료");
        close_requested_ = false;
    }
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, {.5f,.5f});
    if (ImGui::BeginPopupModal("MachStudio 종료", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (busy()) ImGui::TextUnformatted("진행 중인 프로젝트 작업을 마친 뒤 종료할 수 있습니다.");
        else if (unsaved()) ImGui::TextUnformatted("저장하지 않은 변경이 있습니다.");
        else if (assistant_.valid()) ImGui::TextUnformatted("진행 중인 AI 요청을 취소하고 종료할까요?");
        else ImGui::TextUnformatted("편집기를 종료할까요?");
        gap(5);
        if (cancellable()) {
            button("close.cancel_job","진행 중인 작업 취소",Glyph::cross,true,{{"op","cancel_job"},{"id",job_.at("id")}});
            ImGui::SameLine();
        }
        if (unsaved() && !busy()) {
            if (button("close.save","저장 후 종료",Glyph::save,true,{},true)) {
                close_after_job_ = true;
                ask_stop_.request_stop();
                if (native_game()) submit({{"op","save"}});
                else if (script_changed_) apply_script();
                else start_work("save");
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
        }
        if (button("close.discard",unsaved() ? "저장하지 않고 종료" : "종료",Glyph::none,!busy())) {
            closing_ = true;
            ask_stop_.request_stop();
            play_.stop();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (button("close.cancel","취소",Glyph::none)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void Editor::draw()
{
    private_wiki_frame_ = false;
    controls_ = Json::array();
    if (document_.root.empty()) {
        startup();
        dialog();
        if (local_) {
            try { apply(*local_, true); }
            catch (const std::exception& e) { fail(e); }
            local_.reset();
        }
        modifying_ = popup() || ImGui::IsAnyItemActive();
        return;
    }
    toolbar();
    statusbar();
    dockspace();
    shortcuts();
    game_ = {};
    edit_view_visible_ = false;
    modifying_ = false;
    for (auto& p : panels_) {
        p.visible = p.focused = false;
        if (!p.open) continue;
        current_panel_ = p.id;
        if (focus_panel_ == p.id) {
            ImGui::SetNextWindowFocus();
            focus_panel_.clear();
        }
        if (current_panel_ == "wiki") {
            if (const auto* tab = ImGui::FindWindowByName(panel("history").title); tab && tab->DockId)
                ImGui::SetNextWindowDockID(tab->DockId, ImGuiCond_FirstUseEver);
        }
        ImGui::SetNextWindowSize({360*theme_.scale, 380*theme_.scale}, ImGuiCond_FirstUseEver);
        if (current_panel_ == "scene") ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0,0});
        p.visible = ImGui::Begin(p.title, &p.open, ImGuiWindowFlags_NoCollapse |
            (current_panel_ == "scene" ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse : 0));
        if (current_panel_ == "scene") ImGui::PopStyleVar();
        p.pos = ImGui::GetWindowPos();
        p.size = ImGui::GetWindowSize();
        p.focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (p.visible) {
            if (current_panel_ == "scene") scene();
            if (current_panel_ == "hierarchy") hierarchy();
            if (current_panel_ == "inspector") inspector();
            if (current_panel_ == "assets") assets();
            if (current_panel_ == "modules") modules_panel();
            if (current_panel_ == "script") script_panel();
            if (current_panel_ == "character") character_panel();
            if (current_panel_ == "vfx") vfx_panel();
            if (current_panel_ == "wiki") wiki_panel();
            if (current_panel_ == "console") console();
            if (current_panel_ == "history") history();
            if (current_panel_ == "assistant") assistant();
        }
        ImGui::End();
    }
    dialog();
    if (popup()) game_ = {};
    if (local_) {
        try { apply(*local_, true); }
        catch (const std::exception& e) { fail(e); }
        local_.reset();
    }
    viewport_.sync(selected(), tool_, can_edit() && !popup(), edit_view_visible_);
    view_state_ = viewport_.state();
    modifying_ = modifying_ || !view_state_.at("drag_axis").is_null() || !view_state_.at("preview").is_null();
    // An expanded asset browser is a persistent workspace. Its own guarded
    // commands remain usable, while modal dialogs and text edits keep priority.
    const auto& popups = ImGui::GetCurrentContext()->OpenPopupStack;
    const auto* modal = popups.empty() ? nullptr : popups.back().Window;
    asset_popup_idle_ = !modifying_ && !ImGui::IsAnyItemActive() && !ImGui::GetIO().WantTextInput && modal &&
        (std::string_view(modal->Name) == "AI Asset Studio###asset_inspect" ||
         std::string_view(modal->Name) == "##asset_preview");
    modifying_ = modifying_ || popup();
    auto signature = view_state_.at("camera").dump() + view_state_.at("bounds").dump() + filter_ +
        (modifying_ ? "1" : "0");
    for (const auto& p : panels_) signature += std::format("{}{}{}{}{}{}{}", p.open,p.visible,p.focused,p.pos.x,p.pos.y,p.size.x,p.size.y);
    if (signature != last_view_) {
        last_view_ = std::move(signature);
        touch();
    }
}

}
