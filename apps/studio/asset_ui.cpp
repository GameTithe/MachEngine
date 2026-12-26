#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include "asset_ui_internal.hpp"
#include <cmath>
#include <format>

namespace maha::studio::asset_ui {
using namespace ui;
constexpr float short_panel_height = 280; // Reserve the toolbar and footer above a 220 px inspector.

const Json& field(const Json& object, const char* key)
{
    static const Json empty;
    const auto it = object.find(key);
    return it == object.end() ? empty : *it;
}

const Json& list(const Json& object, const char* key)
{
    static const auto empty = Json::array();
    const auto& value = field(object, key);
    return value.is_array() ? value : empty;
}

const std::string& text(const Json& object, const char* key)
{
    static const std::string empty;
    const auto& value = field(object, key);
    return value.is_string() ? value.get_ref<const std::string&>() : empty;
}

bool flag(const Json& object, const char* key)
{
    return field(object, key) == true;
}

int number(const Json& object, const char* key, int fallback)
{
    const auto& value = field(object, key);
    return value.is_number_integer() ? value.get<int>() : fallback;
}

const Json& by_id(const Json& items, const std::string& id)
{
    static const Json empty;
    if (!id.empty())
        for (const auto& item : items)
            if (text(item, "id") == id) return item;
    return empty;
}

const Json& current_version(const Json& asset, const std::string& requested)
{
    const auto& versions = list(asset, "versions");
    const auto& candidate = by_id(versions, requested);
    if (!candidate.is_null()) return candidate;
    const auto& current = by_id(versions, text(asset, "current"));
    if (!current.is_null() || versions.empty()) return current;
    return *std::ranges::max_element(versions, {}, [](const auto& v) { return number(v, "number"); });
}

std::string trim(std::string_view input)
{
    constexpr auto spaces = " \n\r\t";
    const auto start = input.find_first_not_of(spaces);
    return start == std::string_view::npos ? "" : std::string(input.substr(start, input.find_last_not_of(spaces) - start + 1));
}

std::string job_title(const Json& item)
{
    for (auto key : {"name", "prompt", "stage"})
        if (!text(item, key).empty()) return text(item, key);
    return "이미지";
}

std::string version_label(const Json& version)
{
    if (version.is_null()) return "버전 없음";
    const auto count = number(version, "count");
    auto label = std::format("v{:03}", number(version, "number"));
    if (count > 1) label += std::format("  ·  후보 {}/{}", number(version, "attempt"), count);
    return label;
}

bool critical(const Json& version)
{
    return flag(version,"critical") || flag(field(version,"quality"),"critical") || text(version,"status")=="blocked";
}

std::string score_label(const Json& version)
{
    const auto score = number(version, "score", -1);
    if (critical(version)) return "차단";
    return score < 0 ? "미검증" : std::format("{}점", score);
}

ImU32 score_color(const Json& version)
{
    const auto score = number(version, "score", -1);
    if (critical(version)) return red;
    if (score < 0) return muted;
    if (score >= 90) return accent;
    if (score >= 80) return sky;
    return score >= 65 ? amber : red;
}

std::string category_label(const Json& snapshot, const std::string& id)
{
    const auto& label = text(by_id(list(snapshot, "categories"), id), "label");
    return label.empty() ? (id.empty() ? "미분류" : id) : label;
}

std::string style_label(const Json& style)
{
    const auto& name = text(style, "name");
    return name.empty() ? "기본 스타일" : std::format("{}  ·  v{}", name, number(style, "version", 1));
}

Options choices(const Json& items, const char* label)
{
    Options result;
    for (const auto& item : items) result.emplace_back(text(item, "id"), text(item, label));
    return result;
}

void wrap(const std::string& label, ImU32 rgba)
{
    ImGui::PushTextWrapPos(0);
    tint(rgba, label);
    ImGui::PopTextWrapPos();
}

void tip(const char* message)
{
    if (message[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24);
        ImGui::TextUnformatted(message);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void clip_label(ImVec2 min, ImVec2 max, const std::string& label, ImU32 rgba)
{
    if (max.x <= min.x || max.y <= min.y) return;
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(min, max, true);
    draw->AddText({min.x, min.y + (max.y - min.y - ImGui::GetFontSize()) * .5f}, rgba, label.c_str());
    draw->PopClipRect();
}

void next(float need)
{
    if (ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - ImGui::GetItemRectMax().x
        >= need + ImGui::GetStyle().ItemSpacing.x) ImGui::SameLine();
}

bool Frame::running() const { return flag(snapshot, "running"); }
bool Frame::ready() const { return can_edit && !pending && !sent; }

void Frame::record(const std::string& id, const std::string& label, bool enabled,
                   const char* kind, const Json& command)
{
    if (!ImGui::IsItemVisible()) return;
    enabled = enabled && !(ImGui::GetItemFlags() & ImGuiItemFlags_Disabled);
    const auto origin = ImGui::GetItemRectMin(), size = ImGui::GetItemRectSize();
    Json node{{"id", "asset_studio." + id}, {"label", label}, {"kind", kind}, {"panel", "character"},
              {"enabled", enabled}, {"visible", true}, {"focused", ImGui::IsItemFocused()},
              {"active", ImGui::IsItemActive()}, {"bounds", {origin.x, origin.y, size.x, size.y}}};
    if (command.is_object()) node["command"] = command;
    data.controls.push_back(std::move(node));
}

void Frame::send(Json message)
{
    if (sent || pending) return;
    if (!message.contains("op")) message["op"] = "asset_studio";
    // Save or start exactly the items shown when the user clicked.
    const auto& action = text(message,"action");
    if ((action == "edit" || action == "run") && field(snapshot,"revision").is_number_unsigned())
        message["revision"] = field(snapshot,"revision");
    sent = true;
    data.notice.clear();
    submit(std::move(message));
}

bool Frame::button(const std::string& id, const char* label, bool enabled, bool primary,
                   bool active, float width, Glyph glyph)
{
    const auto origin = ImGui::GetCursorScreenPos();
    const float pad = glyph == Glyph::none ? 0 : (*label ? 22 : 16)*s;
    const float w = width > 0 ? width : ImGui::CalcTextSize(label).x + pad + 18*s;
    const float h = ImGui::GetFrameHeight();
    ImGui::PushID(id.c_str());
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton("##button", {std::max(w, 1.f), h}, ImGuiButtonFlags_EnableNav);
    if (ImGui::IsItemVisible()) {
        const bool hover = ImGui::IsItemHovered() || ImGui::IsItemActive();
        const ImU32 bg = !enabled ? IM_COL32(37,43,52,255) : primary ? (hover ? aqua : accent)
            : active ? IM_COL32(37,77,78,255) : hover ? IM_COL32(59,71,89,255) : IM_COL32(45,52,65,255);
        const ImU32 fg = !enabled ? IM_COL32(117,130,150,255) : primary ? top : active ? aqua : ink;
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin, origin + ImVec2(w,h), bg, 5*s);
        if (ImGui::IsItemFocused() && ImGui::GetIO().NavVisible)
            draw->AddRect(origin, origin + ImVec2(w,h), accent, 5*s);
        const auto left = std::max(3*s, (w - ImGui::CalcTextSize(label).x - pad) / 2);
        if (glyph != Glyph::none) icon(glyph, origin + ImVec2(left + 8*s,h*.5f), fg, 16*s);
        clip_label(origin + ImVec2(left + pad,0), origin + ImVec2(w-2*s,h), label, fg);
        record(id, label, enabled);
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return pressed;
}

bool Frame::combo(const std::string& id, const char* label, std::string& value, const Options& options,
                  float width)
{
    const auto it = std::ranges::find_if(options, [&](const auto& v) { return v.first == value; });
    const auto& selected = it == options.end() ? value : it->second;
    ImGui::PushID(id.c_str());
    ImGui::SetNextItemWidth(width);
    const auto cap = std::max(1.f,ImGui::GetMainViewport()->WorkSize.x-32*s);
    ImGui::SetNextWindowSizeConstraints({std::min(cap,246*s),0},{std::min(cap,680*s),365*s});
    bool changed = false;
    if (ImGui::BeginCombo("##field", selected.c_str())) {
        int index = 0;
        for (const auto& [key, name] : options) {
            ImGui::PushID(index++);
            const bool chosen = value == key;
            if (ImGui::Selectable("##option", chosen)) {
                changed = value != key;
                value = key;
            }
            clip_label(ImGui::GetItemRectMin() + ImVec2(5*s, 0), ImGui::GetItemRectMax(), name, ink);
            if (chosen) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    record(id, label, true, "combo");
    ImGui::PopID();
    return changed;
}

bool Frame::entry(const std::string& id, const char* label, std::string& value,
                  const char* hint, int rows, float width)
{
    ImGui::PushID(id.c_str());
    ImGui::SetNextItemWidth(width);
    const bool changed = rows == 1
        ? ImGui::InputTextWithHint("##field", hint, &value)
        : ImGui::InputTextMultiline("##field", &value, {width, ImGui::GetTextLineHeight()*rows + 15*s},
                                    ImGuiInputTextFlags_WordWrap);
    record(id, label, true, "text");
    ImGui::PopID();
    return changed;
}

bool Frame::check(const std::string& id, const char* label, bool& value)
{
    ImGui::PushID(id.c_str());
    const bool pressed = ImGui::Checkbox(label, &value);
    record(id, label, true, "checkbox");
    ImGui::PopID();
    return pressed;
}

std::string Frame::choose_image()
{
    std::array<wchar_t, 32768> file{};
    OPENFILENAMEW spec{sizeof(OPENFILENAMEW)};
    spec.hwndOwner = static_cast<HWND>(window);
    spec.lpstrFilter = L"이미지 (PNG, JPEG)\0*.png;*.jpg;*.jpeg\0\0";
    spec.lpstrFile = file.data();
    spec.nMaxFile = static_cast<DWORD>(file.size());
    spec.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_DONTADDTORECENT;
    if (!GetOpenFileNameW(&spec)) {
        if (CommDlgExtendedError()) data.notice = "파일을 선택할 수 없습니다.";
        return {};
    }
    const auto name = utf8(fs::path(file.data()));
    if (path(name, true).empty()) {
        data.notice = "이 PC에 저장한 이미지를 선택하세요.";
        return {};
    }
    return name;
}

fs::path reference_path(const std::string& name, bool local)
{
    if (name.empty() || name.size() > 32767 || name.find('\0') != std::string::npos) return {};
    const auto file = fs::u8path(name);
    if (file.has_root_path() && !(local && file.is_absolute() && file.root_name().native().size() == 2)) return {};
    for (const auto& part : file.relative_path()) {
        const auto& segment = part.native();
        if (segment==L".") continue;
        if (segment.empty() || segment.back()==L'.' || segment.back()==L' ' ||
            segment.find_first_of(L":*?<>\"|") != std::wstring::npos) return {};
    }
    return file;
}

fs::path Frame::path(const std::string& name, bool local) const
{
    const auto file = reference_path(name,local);
    return file.empty() || file.has_root_path() ? file : root / file;
}

void Frame::draw_image(const fs::path& source, ImVec2 min, ImVec2 max, unsigned resolution)
{
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, max, inset, 5*s);
    const auto texture = source.empty() ? 0 : preview.image(source, resolution);
    const auto size = texture ? preview.image_size(source, resolution) : ImVec2{};
    if (!texture || size.x <= 0 || size.y <= 0) {
        icon(Glyph::cube, (min + max) * .5f, IM_COL32(100,122,146,255), std::min(32*s,(max.y-min.y)*.46f));
        return;
    }
    const auto scale = std::min((max.x-min.x)/size.x, (max.y-min.y)/size.y);
    const auto origin = min + (max-min-size*scale)*.5f;
    draw->AddImage(texture, origin, origin + size*scale);
}

void Frame::picture(const std::string& id, const std::string& file, float height, bool local)
{
    const auto source = path(file, local);
    const auto size = ImVec2(std::max(1.f, ImGui::GetContentRegionAvail().x), height);
    const auto origin = ImGui::GetCursorScreenPos();
    ImGui::PushID(id.c_str());
    if (ImGui::InvisibleButton("##picture", size) && !source.empty()) {
        data.zoom_path = utf8(source);
        data.show_image = true;
    }
    if (ImGui::IsItemVisible()) {
        draw_image(source, origin, origin + size, height > 160*s ? 768 : 256);
        record(id, "이미지 확대", !source.empty(), "image");
        tip("클릭해서 크게 보기");
    }
    ImGui::PopID();
}

void Frame::navigation()
{
    const auto area = ImGui::GetContentRegionAvail();
    const auto width = area.x;
    const bool short_dock = !popup && area.y < short_panel_height*s;
    if (short_dock) data.inspect = false;
    const bool compact = width < (short_dock ? 780 : 535)*s;
    const bool tiny = width < 318*s;
    const auto count = data.jobs.active.size() + data.jobs.pending.size();
    const auto count_label = count > 0 ? std::format("대기열 {}", count) : "대기열";
    const auto select_tab = [&](const char* id, const char* title, Glyph glyph) {
        if (button(std::string("tab.") + id, title, true, false, data.tab == id, 0, compact ? Glyph::none : glyph)) {
            data.tab = id;
            data.inspect = false;
            if (data.tab != "library" && (width < 555*s || ImGui::GetContentRegionAvail().y < 295*s))
                data.expanded = true;
        }
    };
    if (width >= (short_dock ? 1080 : 812)*s) {
        ImGui::AlignTextToFramePadding();
        strong(theme, "AI Asset Studio");
        ImGui::SameLine(0,16*s);
    }
    if (tiny) {
        if (combo("tab", "화면", data.tab, {{"library","라이브러리"},{"generate","생성"},
                  {"queue",count_label},{"styles","스타일"}}, std::max(80*s,width-46*s))) {
            data.inspect = false;
            if (data.tab != "library") data.expanded = true;
        }
    } else {
        select_tab("library", compact ? "에셋" : "라이브러리", Glyph::grid);
        ImGui::SameLine();
        select_tab("generate", "생성", Glyph::sparkle);
        ImGui::SameLine();
        select_tab("queue", compact ? "대기열" : count_label.c_str(), Glyph::list);
        ImGui::SameLine();
        select_tab("styles", "스타일", Glyph::settings);
    }
    const float right = ImGui::GetCursorScreenPos().x + width;
    const bool refresh = width > 398*s;
    const float expand_width = compact ? 34*s : 100*s;
    const auto tools = expand_width + (refresh ? 34*s + ImGui::GetStyle().ItemSpacing.x : 0);
    ImGui::SameLine();
    const auto space = right - ImGui::GetCursorScreenPos().x - tools - ImGui::GetStyle().ItemSpacing.x;
    if (short_dock && space >= 182*s && data.tab == "library" && !data.inspect) {
        inline_filters = true;
        update_index();
        filters(std::min(space, 528*s));
        ImGui::SameLine();
    }
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f,right-ImGui::GetCursorScreenPos().x-tools));
    if (refresh) {
        const auto now = ImGui::GetTime();
        if (button("sync", "", !pending && !sent && now >= data.next_sync, false, false, 34*s, Glyph::reload)) {
            data.next_sync = now + 1;
            send({{"action","sync"}});
        }
        tip(running() ? "생성 중에는 작업 상태만 새로고침합니다." : "라이브러리 새로고침");
        ImGui::SameLine();
    }
    if (button("expand", compact ? "" : popup ? "패널 보기" : "크게 보기", true, false, false,
               expand_width, popup ? Glyph::cross : Glyph::scale))
        data.expanded = !popup;
    tip(popup ? "에디터 패널로 돌아가기" : "작업 공간 넓히기");
}

void Frame::footer()
{
    const auto& queue = list(snapshot, "queue");
    const auto& error = text(snapshot, "error");
    const auto* busy = data.jobs.active.empty() ? nullptr : &queue[data.jobs.active.front()];
    auto color = muted;
    std::string label;
    if (!error.empty()) {
        color = red;
        label = error;
    } else if (!data.notice.empty()) {
        color = amber;
        label = data.notice;
    } else if (pending) {
        color = aqua;
        label = "명령 처리 중";
    } else if (busy) {
        color = aqua;
        label = std::format("{}    {}  ·  {}/{}", text(*busy,"stage"), job_title(*busy), number(*busy,"attempt"), number(*busy,"count"));
    } else if (!can_edit) {
        color = amber;
        label = "편집을 마치고 프로젝트를 저장하면 생성과 등록을 시작할 수 있어요.";
    } else if (!text(snapshot, "message").empty()) {
        label = text(snapshot, "message");
    } else {
        label = "프로젝트 스타일    " + style_label(by_id(list(snapshot, "styles"), text(snapshot, "active_style")));
    }
    const auto pos = ImGui::GetCursorScreenPos();
    const auto size = ImVec2(std::max(1.f, ImGui::GetContentRegionAvail().x), ImGui::GetTextLineHeight() + 5*s);
    if (ImGui::InvisibleButton("##studio_status", size) && busy) data.tab = "queue";
    ImGui::GetWindowDrawList()->AddCircleFilled(pos + ImVec2(6*s,size.y*.5f), 3*s, color);
    clip_label(pos + ImVec2(18*s,0), pos + size, label, color);
    tip(label.c_str());
    record("status", label, true, "status");
}

void Frame::base()
{
    navigation();
    const float footer_height = ImGui::GetTextLineHeight() + 5*s + ImGui::GetStyle().ItemSpacing.y;
    const auto remaining = ImGui::GetContentRegionAvail().y;
    const bool status = remaining > footer_height + (inline_filters ? 53 : 88)*s ||
                        !text(snapshot,"error").empty() || pending || running();
    const float h = std::max(45*s, remaining - (status ? footer_height : 0));
    if (ImGui::BeginChild("##studio_body", {0,h})) {
        if (data.tab == "library") library();
        else if (data.tab == "generate") generation();
        else if (data.tab == "queue") history_queue();
        else if (data.tab == "styles") styles();
    }
    ImGui::EndChild();
    if (status) footer();

    if (data.show_image) {
        ImGui::OpenPopup("이미지 보기###asset_image", ImGuiPopupFlags_NoOpenOverExistingPopup);
        data.show_image = false;
    }
    if (ImGui::IsPopupOpen("이미지 보기###asset_image")) {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, {.5f, .5f});
        ImGui::SetNextWindowSize(viewport->Size * .82f);
        bool open = true;
        if (ImGui::BeginPopupModal("이미지 보기###asset_image", &open, ImGuiWindowFlags_NoSavedSettings |
                                  ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
            const auto pos = ImGui::GetCursorScreenPos();
            draw_image(path(data.zoom_path, true), pos, pos + ImGui::GetContentRegionAvail(), 2048);
            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
}

void Frame::render()
{
    data.controls = Json::array();
    reconcile();
    ImGui::PushID("asset_studio");
    const bool short_dock = ImGui::GetContentRegionAvail().y < short_panel_height*s;
    constexpr auto title = "AI Asset Studio###asset_inspect";
    // The editor may have replaced this popup with its unsaved-work confirmation.
    if (data.expanded && !ImGui::IsPopupOpen(title))
        ImGui::OpenPopup(title, ImGuiPopupFlags_NoOpenOverExistingPopup);
    if (ImGui::IsPopupOpen(title)) {
        const auto* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Always, {.5f,.5f});
        ImGui::SetNextWindowSize({std::min(1580*s, viewport->Size.x*.96f),
                                  std::min(1010*s, viewport->Size.y*.93f)});
        if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings)) {
            popup = true;
            const bool nested = preview.fullscreen() || ImGui::IsPopupOpen("이미지 보기###asset_image");
            const bool closing_from_editor = !data.expanded;
            base();
            if (!data.expanded || (!nested && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
                && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape))) {
                data.expanded = false;
                data.inspect = false;
                if (short_dock && !closing_from_editor) data.tab = "library";
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    } else {
        base();
    }
    ImGui::PopID();
}
} // namespace maha::studio::asset_ui

namespace maha::studio {
struct AssetUi::Impl : asset_ui::UiState {};

AssetUi::AssetUi() : impl_(std::make_unique<Impl>()) {}
AssetUi::~AssetUi() = default;
void AssetUi::reset() { impl_ = std::make_unique<Impl>(); }
const Json& AssetUi::controls() const { return impl_->controls; }

void AssetUi::draw(Theme& theme, void* window, const fs::path& project, const Json& snapshot,
                   bool can_edit, bool pending, const Submit& submit, ModelPreview& preview, bool saved)
{
    if (!impl_->project.empty() && project != impl_->project) reset();
    impl_->project = project;
    impl_->displayed_art.clear();
    asset_ui::Frame{*impl_, theme, window, project, snapshot, can_edit, pending, submit, preview, theme.scale, saved}.render();
}

Json AssetUi::state(bool visible) const
{
    const auto& d = *impl_;
    return {{"tab",d.tab}, {"asset",d.selected}, {"version",d.version}, {"detail",d.detail},
            {"displayed_art",visible ? d.displayed_art : ""}, {"compare_version",d.reference}, {"expanded",d.expanded}, {"search",d.search},
            {"category",d.category}, {"folder",d.folder}, {"favorites",d.favorites}, {"sort",d.sort},
            {"form",{{"category",d.generate.category},{"count",d.generate.attempts},{"bulk",d.generate.bulk},
                     {"name",d.generate.name},{"prompt",d.generate.prompt},{"has_image",!d.generate.image.empty()},
                     {"source_asset",d.generate.asset},{"source_version",d.generate.version},{"variation",d.generate.variation},
                     {"visual",d.generate.visual},{"repair",d.generate.repair},{"style_id",d.generate.style}}},
            {"style_id",d.style.id}, {"controls",visible ? d.controls : Json::array()}};
}

void AssetUi::apply(const Json& args)
{
    auto& d = *impl_;
    auto string_arg = [&](const char* key, const std::string& fallback, std::initializer_list<std::string_view> choices = {}) {
        if (!args.contains(key)) return fallback;
        auto value = args.at(key).get<std::string>();
        if (value.size() > 1024 || value.find('\0') != std::string::npos ||
            (choices.size() && std::ranges::find(choices, value) == choices.end()))
            throw std::invalid_argument(std::string("Invalid asset studio ") + key);
        return value;
    };
    // Validate all fields before changing the current selection.
    const auto tab = string_arg("tab",d.tab,{"library","generate","queue","styles"});
    const auto detail = string_arg("detail",d.detail,{"model","art","compare","history","quality","info"});
    const auto search = string_arg("search",d.search);
    const auto category = string_arg("category",d.category);
    const auto folder = string_arg("folder",d.folder);
    const auto sort = string_arg("sort",d.sort,{"newest","name","score"});
    const auto favorites = args.value("favorites",d.favorites);
    const auto expanded = args.value("expanded",d.expanded);
    const auto asset = string_arg("asset",d.selected);
    const auto version = string_arg("version",asset == d.selected ? d.version : "");
    const auto compare = string_arg("compare_version",asset == d.selected ? d.reference : "");
    const auto art = string_arg("art_image",asset == d.selected ? d.art_image : "");
    if (args.contains("art_image") || asset != d.selected) d.art_job.clear();
    d.art_image = art;
    d.tab = tab;
    d.detail = detail;
    d.search = search;
    d.category = category;
    d.folder = folder;
    d.favorites = favorites;
    d.sort = sort;
    d.expanded = expanded;
    d.selected = asset;
    d.version = version;
    d.reference = compare;
    if (!compare.empty()) d.compare_source = "version";
    if (args.contains("asset") || args.contains("detail")) d.inspect = !asset.empty();
}
}
