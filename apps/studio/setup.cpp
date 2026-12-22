#include "style.hpp"

#include <imgui_stdlib.h>
#include <algorithm>
#include <cctype>
#include <format>

namespace maha::studio {
using namespace ui;

namespace {
const Json* preset_info(const Json& list, const std::string& id)
{
    const auto it = std::ranges::find_if(list, [&](const Json& item) { return item.at("id") == id; });
    return it == list.end() ? nullptr : &*it;
}

std::string name_error(const fs::path& workspace, const std::string& name)
{
    if (name.empty()) return {};
    if (name.size() > 120) return "프로젝트 이름을 120바이트 이내로 줄여 주세요.";
    if (name.find_first_of("\\/:?*|\"<>") != std::string::npos || name.ends_with('.') || name.ends_with(' ') ||
        std::ranges::any_of(name, [](unsigned char ch) { return ch < 32; }))
        return "폴더에 쓸 수 없는 문자 또는 끝의 공백과 마침표를 지워 주세요.";
    auto stem = name.substr(0, name.find('.'));
    while (stem.ends_with(' ')) stem.pop_back();
    for (auto& ch : stem) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$" ||
        ((stem.starts_with("COM") || stem.starts_with("LPT")) &&
          ((stem.size() == 4 && stem.back() >= '1' && stem.back() <= '9') ||
           stem.substr(3) == "¹" || stem.substr(3) == "²" || stem.substr(3) == "³")))
        return "Windows에서 사용하는 예약 이름입니다. 다른 이름을 입력하세요.";
    std::error_code error;
    const auto status = fs::symlink_status(workspace / fs::u8path(name), error);
    if (status.type() == fs::file_type::not_found) return {};
    return error ? "작업 폴더에 접근할 수 없습니다." : "같은 이름의 파일이나 폴더가 있습니다.";
}

void binding_table(const Json& labels, const Json& current, const Json& next)
{
    const bool comparing = current != next;
    if (!ImGui::BeginTable("roles", comparing ? 3 : 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("역할", ImGuiTableColumnFlags_WidthStretch, .8f);
    ImGui::TableSetupColumn("현재 연결", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    if (comparing) {
        ImGui::TableSetupColumn("변경 후", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableHeadersRow();
    }
    const auto cell = [&](std::string id, ImU32 color) {
        ImGui::TableNextColumn();
        tint(color, labels.value(id, id));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", id.c_str());
    };
    for (auto slot : {"camera.primary", "control.player", "aim.player", "movement.player", "render.style", "rules.main"}) {
        const auto before = current.value(slot, "-"), after = next.value(slot, "-");
        ImGui::TableNextRow();
        cell(slot, muted);
        cell(before, ink);
        if (comparing) cell(after, before == after ? muted : amber);
    }
    ImGui::EndTable();
}

void controls_hint(const Json& labels, const Json& bindings)
{
    const auto role = [&](const char* slot) {
        const auto id = bindings.at(slot).get<std::string>();
        return labels.value(id, id);
    };
    ImGui::TextWrapped("%s   /   %s 조준", role("control.player").c_str(), role("aim.player").c_str());
    if (bindings.at("control.player") == "maha.control.top_down")
        tint(muted, "클릭 이동은 미지원 · 경로 탐색과 클릭 조작 모듈이 필요합니다.");
    else if (bindings.at("camera.primary") == "maha.camera.first_person")
        tint(muted, "내 화면에서 캐릭터의 머리를 숨깁니다.");
    else
        tint(muted, "마우스로 캐릭터 주위를 회전합니다.");
}
}

void Editor::project_setup()
{
    const auto& saved = document_.saved;
    const auto& presets = saved.at("presets");
    if (pending_new_) {
        pending_new_ = false;
        new_name_.clear();
        new_error_.clear();
        new_preset_ = "action.third_person.toon";
        if (!preset_info(presets, new_preset_) && !presets.empty()) new_preset_ = presets.front().at("id");
        ImGui::OpenPopup("새 프로젝트");
    }
    auto* view = ImGui::GetMainViewport();
    const auto s = theme_.scale;
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Appearing, {.5f,.5f});
    const auto width = std::min(544*s, view->Size.x * .96f);
    ImGui::SetNextWindowSizeConstraints({width,0}, {width,view->Size.y * .94f});
    if (!ImGui::BeginPopupModal("새 프로젝트", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    strong(theme_, "아레나");
    ImGui::SameLine();
    tint(muted, "Windows x64   /   DirectX 12");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (ImGui::InputTextWithHint("##name", "프로젝트 이름", &new_name_))
        new_error_ = name_error(workspace_, new_name_);
    record("project.name", "프로젝트 이름", true, {}, new_name_, "text");
    ImGui::PushTextWrapPos(0);
    if (!new_error_.empty()) tint(red, new_error_);
    else tint(muted, utf8(workspace_ / fs::u8path(new_name_)));
    ImGui::PopTextWrapPos();
    ImGui::SeparatorText("카메라");
    const auto start = new_preset_.find('.') + 1;
    std::string camera = new_preset_.substr(start, new_preset_.rfind('.') - start);
    std::string style = new_preset_.substr(new_preset_.rfind('.') + 1);
    const auto option = [&](const char* group, std::string& field, const char* key, const char* label, int index, int count) {
        if (index) ImGui::SameLine();
        const float w = (ImGui::GetContentRegionAvail().x - (count-index-1)*ImGui::GetStyle().ItemSpacing.x) / (count-index);
        if (button(std::format("project.{}.{}", group, key).c_str(), label, Glyph::none, true, {}, field == key, w/s))
            field = key;
    };
    option("camera", camera, "first_person", "1인칭", 0, 3);
    option("camera", camera, "third_person", "3인칭", 1, 3);
    option("camera", camera, "top_down", "탑다운", 2, 3);
    ImGui::SeparatorText("화풍");
    option("style", style, "toon", "툰", 0, 2);
    option("style", style, "pbr", "물리 기반 렌더링 (PBR)", 1, 2);
    new_preset_ = "action." + camera + "." + style;
    const auto* preset = preset_info(presets, new_preset_);
    const bool ready = preset && preset->at("target") == "windows-x64";
    ImGui::SeparatorText("조작과 필수 모듈");
    if (ready) {
        const auto& order = preset->at("activation_order");
        const auto& bindings = preset->at("bindings");
        controls_hint(saved.at("labels"), bindings);
        tint(aqua, std::format("필수 모듈 {}개 · 의존성 및 충돌 검사 통과", order.size()));
        if (ImGui::TreeNode("연결과 활성화 순서")) {
            binding_table(saved.at("labels"), bindings, bindings);
            unsigned i = 1;
            for (const auto& item : order) ImGui::Text("%02u   %s", i++, item.get_ref<const std::string&>().c_str());
            ImGui::TreePop();
        }
    } else {
        tint(red, "이 조합으로 프로젝트를 만들 수 없습니다.");
        if (const auto* issue = preset_info(saved.at("unavailable"), new_preset_))
            ImGui::TextWrapped("%s   %s", issue->at("code").get_ref<const std::string&>().c_str(),
                               issue->at("message").get_ref<const std::string&>().c_str());
    }
    ImGui::Separator();
    const bool valid = ready && !new_name_.empty() && new_error_.empty() && can_edit() && !dirty_ && !assistant_.valid();
    if (button("project.create", "프로젝트 만들기", Glyph::plus, valid, {}, true)) {
        new_error_ = name_error(workspace_, new_name_);
        if (new_error_.empty()) {
            start_work("create", workspace_ / fs::u8path(new_name_), new_preset_);
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (button("project.cancel", "취소", Glyph::none) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Editor::game_settings()
{
    const auto& params = document_.saved.at("parameters");
    const auto& labels = document_.saved.at("labels");
    const auto s = theme_.scale;
    const bool enabled = can_configure();
    const bool wide = ImGui::GetContentRegionAvail().x >= 595*s;
    const auto field = [&](const char* key, auto& value) {
        using T = std::remove_reference_t<decltype(value)>;
        constexpr bool integral = std::is_integral_v<T>;
        const auto& meta = params.at(key);
        const auto min = meta.at("min").get<T>(), max = meta.at("max").get<T>(), initial = meta.at("default").get<T>();
        const auto& label = labels.at(key).get_ref<const std::string&>();
        const auto unit = meta.value("unit", "");
        ImGui::PushID(key);
        ImGui::AlignTextToFramePadding();
        tint(ink, label);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x-84*s, 70*s, 132*s));
        ImGui::BeginDisabled(!enabled);
        const auto fmt = integral ? std::string("%d") : "%.2f " + unit;
        ImGui::DragScalar("##value", integral ? ImGuiDataType_S32 : ImGuiDataType_Double, &value,
            integral ? .5f : .05f, &min, &max, fmt.c_str(), ImGuiSliderFlags_AlwaysClamp);
        record(std::string("settings.") + key, label, enabled, {}, value, integral ? "integer" : "number");
        if (ImGui::IsItemActive()) modifying_ = true;
        if (ImGui::IsItemDeactivatedAfterEdit()) submit({{"op","profile"}, {key,value}});
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", std::format("범위 {} ~ {} {}   /   기본값 {} {}\n드래그로 조정 · Ctrl+클릭으로 직접 입력",
                min, max, unit, initial, unit).c_str());
        ImGui::EndDisabled();
        ImGui::SameLine();
        const auto tip = std::format("{} 기본값 {} {} 복원", label, initial, unit);
        button((std::string("reset.") + key).c_str(), "기본값", Glyph::none, enabled && value != initial,
               {{"op","profile"}, {key,initial}}, false, 0, tip.c_str());
        ImGui::PopID();
    };
    field("movement_speed", speed_edit_);
    if (wide) ImGui::SameLine(0,26*s);
    field("damage", damage_edit_);
}

void Editor::modules_panel()
{
    const auto s = theme_.scale;
    const auto& saved = document_.saved;
    const auto& labels = saved.at("labels");
    const auto& bindings = draft().project.at("bindings");
    const auto& profile = draft().project.at("preset").at("id").get_ref<const std::string&>();
    const auto& order = draft().activation_order;
    const bool verified = play_.active() && !busy() && !dirty_ && runtime_.at("revision") == revision() &&
        runtime_.at("gpu").at("submitted_frames") > 0 && runtime_.at("gpu").at("errors") == 0;
    strong(theme_, "프로젝트 설정");
    ImGui::SameLine();
    badge(verified ? "DX12 실행 확인" : dirty_ ? "저장 전" : "실행 검증 대기", verified ? aqua : muted);
    if (ImGui::GetContentRegionAvail().x > 330*s) {
        ImGui::SameLine();
        tint(muted, play_.active() ? "플레이 중 변경 시 현재 라운드를 복원합니다." : "Ctrl+S  저장 및 검증     Ctrl+Z  실행 취소");
    }
    game_settings();
    ImGui::SeparatorText("카메라와 화풍");
    const auto& presets = saved.at("presets");
    const auto columns = std::clamp(static_cast<int>((ImGui::GetContentRegionAvail().x+ImGui::GetStyle().ItemSpacing.x) /
        (130*s+ImGui::GetStyle().ItemSpacing.x)), 1, 6);
    unsigned i{};
    for (const auto& preset : presets) {
        const auto& id = preset.at("id").get_ref<const std::string&>();
        if (i++ % columns) ImGui::SameLine();
        const bool current = id == profile;
        const Json command = current ? Json{} : Json{{"op","profile"},{"preset",id}};
        button(id.c_str(), profile_label(id).c_str(), Glyph::none, can_configure(), command, current, 130);
        if (!current && (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) ||
                         (ImGui::GetIO().NavVisible && ImGui::IsItemFocused()))) {
            const auto& next = preset.at("bindings");
            ImGui::SetNextWindowSize({std::min(474*s, ImGui::GetMainViewport()->Size.x * .94f), 0});
            if (ImGui::BeginTooltip()) {
                tint(amber, "전환 미리보기    /    " + profile_label(id));
                controls_hint(labels, next);
                binding_table(labels, bindings, next);
                ImGui::EndTooltip();
            }
        }
    }
    controls_hint(labels, bindings);
    if (ImGui::CollapsingHeader("현재 연결")) binding_table(labels, bindings, bindings);
    for (const auto& issue : saved.at("unavailable"))
        ImGui::TextWrapped("%s", (profile_label(issue.at("id")) + "   " + issue.at("code").get<std::string>() +
            "   " + issue.at("message").get<std::string>()).c_str());
    const auto& installed = saved.at("installed");
    if (!ImGui::CollapsingHeader(std::format("설치됨 {}   /   선택됨 {}   /   활성화됨 {}###packages",
            installed.size(), order.size(), bindings.size()).c_str())) return;
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "모듈 이름 또는 ID로 검색", &module_filter_);
    record("settings.filter", "모듈 검색", true, {}, module_filter_, "text");
    if (!ImGui::BeginTable("packages", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("모듈", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("활성화 순서", ImGuiTableColumnFlags_WidthStretch, .8f);
    ImGui::TableSetupColumn("활성화 역할", ImGuiTableColumnFlags_WidthStretch, .9f);
    ImGui::TableHeadersRow();
    for (const auto& item : installed) {
        const auto& id = item.get_ref<const std::string&>();
        const auto label = labels.value(id, id);
        if (!label.contains(module_filter_) && !id.contains(module_filter_)) continue;
        const auto& manifest = catalog_.packages.at(id).manifest;
        const auto selected = std::ranges::find(order, item);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        tint(selected == order.end() ? muted : ink, label);
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::Text("%s   v%s", id.c_str(), manifest.at("version").get_ref<const std::string&>().c_str());
            for (const auto& dep : manifest.at("dependencies"))
                ImGui::Text("필수    %s", dep.at("id").get_ref<const std::string&>().c_str());
            ImGui::EndTooltip();
        }
        ImGui::TableNextColumn();
        if (selected == order.end()) tint(muted, "설치됨");
        else tint(sky, std::format("{:02}   선택됨", 1 + std::distance(order.begin(), selected)));
        ImGui::TableNextColumn();
        for (const auto& [slot, owner] : bindings.items()) if (owner == item) tint(aqua, labels.value(slot, slot));
    }
    ImGui::EndTable();
}
}
