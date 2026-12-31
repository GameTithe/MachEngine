#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include "style.hpp"
#include <imgui_stdlib.h>
#include "engine/assets/ready.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace maha::studio {
using namespace ui;

void Editor::native_dialog()
{
    constexpr auto title = "게임 모듈 실행 허용";
    if (open_trust_) {
        open_trust_ = false;
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {.5f, .5f});
    if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
    const auto s = theme_.scale;
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 480 * s);
    strong(theme_, "이 프로젝트의 코드를 실행할까요?");
    gap(4*s);
    tint(aqua, utf8(document_.root));
    gap(4*s);
    ImGui::TextUnformatted("저장 검증, 플레이, 내보내기 과정에서 프로젝트의 CMake 스크립트와 C++ 프로그램이 이 PC에서 실행됩니다. 출처를 신뢰할 때만 허용하세요.");
    gap(8*s);
    ImGui::PopTextWrapPos();
    if (button("game.trust.cancel", "취소", Glyph::none)) {
        native_pending_ = nullptr;
        close_after_job_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    // No bridge action grants permission, even when a script requests the dialog's button ID.
    if (button("game.trust.allow", "이 프로젝트를 열어 둔 동안 허용", Glyph::play, true, {}, true)) {
        trust_native_ = true;
        if (native_pending_.is_object()) submit(std::move(native_pending_));
        native_pending_ = nullptr;
        ImGui::CloseCurrentPopup();
        touch();
    }
    ImGui::EndPopup();
}

void Editor::native_sources()
{
    const auto& game = *native_game();
    const auto& values = game.at("values");
    const auto& fields = game.at("fields");
    const auto first = std::ranges::find_if(fields, [](const Json& f){ return f.at("type") == "luau"; });
    const bool scripts = first != fields.end();
    const auto scale = theme_.scale;
    const bool enabled = !busy() && !play_.active() && !closing_;
    if (scripts) {
        if (native_script_key_.empty()) native_script_key_ = first->at("key").get<std::string>();
        if (!script_changed_) script_text_ = values.at(native_script_key_).get<std::string>();
        for (const auto& field : fields) {
            if (field.at("type") != "luau") continue;
            const auto& key = field.at("key").get_ref<const std::string&>();
            if (button(("game.source."+key).c_str(),field.at("label").get_ref<const std::string&>().c_str(),
                       Glyph::file,!script_changed_,{},key == native_script_key_)) {
                native_script_key_ = key;
                script_text_ = values.at(key).get<std::string>();
            }
            ImGui::SameLine();
        }
        button("game.source.save","검증 후 저장",Glyph::save,enabled && (script_changed_ || dirty_),{{"op","save"}});
        ImGui::SameLine();
        if (button("game.source.discard","편집 취소",Glyph::undo,enabled && script_changed_)) {
            script_text_ = values.at(native_script_key_).get<std::string>();
            script_changed_ = false;
            touch();
        }
        ImGui::SameLine();
        if (button("game.source.reset","기본값",Glyph::reload,enabled)) {
            for (const auto& field : fields) {
                if (field.at("key") == native_script_key_) script_text_ = field.at("default").get<std::string>();
            }
            script_changed_ = script_text_ != values.at(native_script_key_).get_ref<const std::string&>();
            touch();
        }
        ImGui::SameLine();
    }
    if (button("game.source", "C++ 소스 폴더", Glyph::folder, trust_native_)) {
        const auto path = document_.root / "src";
        if (assets::ordinary_path(path, true)) ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOW);
    }
    if (!scripts) {
        tint(aqua, utf8(document_.root / "src"));
        ImGui::TextWrapped("게임 소스를 수정하고 저장한 다음 빌드하세요. 플레이와 내보내기에 같은 소스가 사용됩니다.");
        return;
    }
    if (job_.value("status","") == "failed") tint(red, job_.value("detail",""));
    else tint(muted, "Luau   /   Ctrl+S로 게임 실행을 검증하고 저장합니다. 검증이 실패하면 마지막 저장본을 유지합니다.");
    ImGui::BeginDisabled(!enabled);
    ImGui::PushFont(theme_.mono, 15);
    const auto size = ImGui::GetContentRegionAvail();
    if (ImGui::InputTextMultiline("##game-script",&script_text_,{size.x,std::max(110*scale,size.y)},ImGuiInputTextFlags_AllowTabInput)) {
        script_changed_ = script_text_ != values.at(native_script_key_).get_ref<const std::string&>();
        touch();
    }
    ImGui::PopFont();
    if (ImGui::IsItemActive()) modifying_ = true;
    record("game.source.editor", native_script_key_, enabled, {}, {{"bytes",script_text_.size()},{"changed",script_changed_}}, "code");
    ImGui::EndDisabled();
}

void Editor::native_settings(const Json& game)
{
    const auto s = theme_.scale;
    const bool enabled = can_edit();
    const float width = ImGui::GetContentRegionAvail().x;
    const auto evidence = verification();
    strong(theme_, document_.saved.at("name").get_ref<const std::string&>().c_str());
    ImGui::SameLine();
    badge(unsaved() ? "저장 전" : evidence.at("verified") == true ? "DX12 검증 완료" : "게임 모듈", aqua);
    if (width > 660*s) ImGui::SameLine(0, 20*s);
    if (!trust_native_) {
        if (button("game.trust", "로컬 빌드 허용", Glyph::settings, enabled)) open_trust_ = true;
    } else {
        tint(muted, "Windows x64   ·   C++   ·   로컬 빌드 허용됨");
    }
    if (width > 660*s) ImGui::SameLine(0, 18*s);
    button("game.export", "Windows 내보내기", Glyph::build, enabled && !dirty_, {{"op","export_game"}},
           false, 0, dirty_ ? "먼저 저장하세요  Ctrl+S" : "실행 파일과 ZIP으로 내보내기");
    if (!last_export_.is_null()) {
        if (width > 850*s) ImGui::SameLine();
        const auto archive = fs::u8path(last_export_.at("archive").get<std::string>());
        if (button("game.folder", "결과 폴더 열기", Glyph::folder)) {
            const auto folder = archive.parent_path();
            if (assets::ordinary_path(folder, true)) ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOW);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", utf8(archive).c_str());
        tint(aqua, "최근 내보내기   /   " + utf8(archive.lexically_relative(document_.root)));
    }
    gap(4*s);
    const auto& fields = game.at("fields");
    const auto& values = game.at("values");
    std::vector<std::string> groups;
    for (const auto& field : fields) {
        if (field.at("type") == "luau") continue;
        const auto name = field.at("group").get<std::string>();
        if (std::ranges::find(groups, name) == groups.end()) groups.push_back(name);
    }
    const auto columns = std::clamp(static_cast<int>(width / (365*s)), 1, 4);
    if (!ImGui::BeginTable("##game-fields", columns, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX))
        return;
    for (const auto& group : groups) {
        ImGui::TableNextColumn();
        ImGui::SeparatorText(group.c_str());
        for (const auto& field : fields) {
            if (field.at("group") != group || field.at("type") == "luau") continue;
            const auto key = field.at("key").get<std::string>();
            const auto label = field.at("label").get<std::string>();
            const auto type = field.at("type").get<std::string>();
            const auto id = "game." + key;
            const auto& current = values.at(key);
            auto next = field_edits_.value(id, current);
            const auto command = [&](const Json& value) {
                return Json{{"op","game_setting"},{"key",key},{"value",value}};
            };
            bool commit = false;
            ImGui::PushID(key.c_str());
            ImGui::AlignTextToFramePadding();
            tint(ink, label);
            const auto available = ImGui::GetContentRegionAvail().x;
            if (available > 265*s && ImGui::GetItemRectSize().x < 147*s)
                ImGui::SameLine(149*s);
            ImGui::BeginDisabled(!enabled);
            ImGui::SetNextItemWidth(std::max(48.f*s, ImGui::GetContentRegionAvail().x - 38*s));
            if (type == "boolean") {
                auto checked = current.get<bool>();
                commit = ImGui::Checkbox("##value", &checked);
                next = checked;
            } else if (type == "choice") {
                const auto& options = field.at("options");
                const auto selected = current.get<int>();
                if (ImGui::BeginCombo("##value", options.at(selected).get_ref<const std::string&>().c_str())) {
                    for (int i = 0; i < static_cast<int>(options.size()); ++i) {
                        ImGui::PushID(i);
                        if (ImGui::Selectable(options.at(i).get_ref<const std::string&>().c_str(), selected == i)) {
                            next = i;
                            commit = true;
                        }
                        if (selected == i) ImGui::SetItemDefaultFocus();
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
            } else {
                if (type == "color") {
                    const auto rgb = next.get<unsigned>();
                    float channels[]{(rgb >> 16) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f};
                    ImGui::ColorEdit3("##value", channels, ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_NoOptions);
                    auto byte = [](float channel) { return static_cast<unsigned>(std::lround(std::clamp(channel, 0.f, 1.f) * 255)); };
                    next = (byte(channels[0]) << 16) | (byte(channels[1]) << 8) | byte(channels[2]);
                } else if (type == "integer") {
                    int v = next.get<int>();
                    ImGui::DragInt("##value", &v, 0.25f, field.at("min").get<int>(), field.at("max").get<int>(),
                                   "%d", ImGuiSliderFlags_AlwaysClamp);
                    next = v;
                } else {
                    double v = next.get<double>();
                    const auto low = field.at("min").get<double>(), high = field.at("max").get<double>();
                    ImGui::DragScalar("##value", ImGuiDataType_Double, &v, .01f, &low, &high, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                    next = v;
                }
                if (ImGui::IsItemActive()) {
                    field_edits_[id] = next;
                    modifying_ = true;
                } else field_edits_.erase(id);
                commit = ImGui::IsItemDeactivatedAfterEdit();
            }
            record(id, label, enabled, command(next), next, type);
            if (commit && next != current) submit(command(next));
            ImGui::EndDisabled();
            ImGui::SameLine(0, 4*s);
            button((id+".reset").c_str(), "", Glyph::undo, enabled && current != field.at("default"),
                   command(field.at("default")), false, 30, "기본값으로 되돌리기");
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}
} // namespace maha::studio
