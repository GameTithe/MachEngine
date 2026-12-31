#include "style.hpp"
#include "engine/commands/project.hpp"

#include <imgui_stdlib.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <map>

namespace maha::studio {
using namespace ui;

namespace {
std::string_view provider_key(std::string_view id)
{
    return id.substr(id.rfind('.') + 1);
}

std::string number_format(const Json& field, double value)
{
    // ImGui rounds dragged values to the display precision, including steps such as 0.125.
    int digits = 2;
    double scale = 100;
    for (const double n : {value, field.at("step").get<double>(), field.at("default").get<double>(),
                           field.at("min").get<double>(), field.at("max").get<double>()}) {
        while (std::round(n * scale) / scale != n) {
            if (digits == 12) return "%.17g";
            scale *= 10;
            ++digits;
        }
    }
    return std::format("%.{}f", digits);
}

const Json* preset_info(const Json& list, const std::string& id)
{
    const auto it = std::ranges::find_if(list, [&](const Json& item) { return item.at("id") == id; });
    return it == list.end() ? nullptr : &*it;
}

std::string name_error(const fs::path& workspace, const std::string& name)
{
    if (name.empty()) return {};
    if (name.starts_with(".maha-create-")) return "임시 프로젝트 이름은 사용할 수 없습니다.";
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

bool hides_local_head(const Json& bindings)
{
    return bindings.at("camera.primary") == "maha.camera.first_person";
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
    const bool before = hides_local_head(current), after = hides_local_head(next);
    ImGui::TableNextRow();
    cell("내 캐릭터 머리", muted);
    cell(before ? "숨김" : "표시", ink);
    if (comparing) cell(after ? "숨김" : "표시", before == after ? muted : amber);
    ImGui::EndTable();
}

void controls_hint(const Json& labels, const Json& bindings, const Json& parameters)
{
    const auto role = [&](const char* slot) {
        const auto id = bindings.value(slot, std::string(slot));
        return labels.value(id, id);
    };
    const auto selected = [&](const char* key) {
        if (!parameters.contains(key) || !parameters.at(key).contains("options")) return std::string{};
        const auto& field = parameters.at(key);
        for (const auto& option : field.at("options")) {
            if (option.at("value") != field.at("value")) continue;
            if (option.contains("binding")) return role(option.at("binding").get_ref<const std::string&>().c_str());
            return option.at("label").get<std::string>();
        }
        return std::string{};
    };
    ImGui::TextWrapped("%s · %s   /   %s 조준", selected("movement_mode").c_str(),
        role("control.player").c_str(), selected("aim_mode").c_str());
    if (bindings.at("control.player") == "maha.control.top_down")
        tint(muted, "클릭 이동은 미지원 · 경로 탐색과 클릭 조작 모듈이 필요합니다.");
    else if (hides_local_head(bindings))
        tint(muted, "내 화면에서 캐릭터의 머리를 숨깁니다.");
    else
        tint(muted, "마우스로 캐릭터 주위를 회전합니다.");
}
}

std::string Editor::ProjectChoices::preset() const
{
    return std::format("action.{}.{}", provider_key(camera), provider_key(style));
}

void Editor::module_choices(ChoiceArea area, bool compact, std::string_view role)
{
    const auto& saved = document_.saved;
    const auto& presets = saved.at("presets");
    const auto& labels = saved.at("labels");
    const bool creating = area == ChoiceArea::project;
    const bool toolbar = area == ChoiceArea::toolbar;
    const Json empty_bindings = Json::object();
    const auto& bindings = creating ? empty_bindings : draft().project.at("bindings");
    const auto prefix = creating ? "project" : toolbar ? "toolbar" : "settings";
    const auto enabled = creating || can_configure();
    const auto s = theme_.scale;

    const auto row = [&](const char* group, const char* title, const char* slot, const char* keep,
                         std::string& pending, float menu_width) {
        if (!role.empty() && role != slot) return;
        const auto& choices = saved.at("providers");
        if (!choices.contains(slot) || choices.at(slot).empty()) return;
        const auto& providers = choices.at(slot);
        const auto key = std::format("{}.{}", prefix, group);
        const auto& current = creating ? pending : bindings.at(slot).get_ref<const std::string&>();
        const auto caption = [&](std::string_view provider) {
            return labels.value(std::string(provider), std::string(provider));
        };
        const auto preview = compact ? caption(current) : std::format("{}   {}", title, caption(current));
        ImGui::PushID(key.c_str());
        if (toolbar) {
            ImGui::SetNextItemWidth(menu_width*s);
            ImGui::BeginDisabled(!enabled);
            const bool open = ImGui::BeginCombo("##choice", preview.c_str());
            if (!open) {
                ImGui::EndDisabled();
                record(key, title, enabled, {}, current, "combo");
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s 형식 변경", title);
                ImGui::PopID();
                return;
            }
        } else {
            ImGui::AlignTextToFramePadding();
            tint(ink, std::string(title) + " 형식");
            if (ImGui::GetContentRegionAvail().x >= 283*s) ImGui::SameLine(0, (82*s - ImGui::GetItemRectSize().x));
        }
        const auto count = static_cast<float>(providers.size());
        const float width = (ImGui::GetContentRegionAvail().x - (count-1)*ImGui::GetStyle().ItemSpacing.x) / count;
        bool first = true;
        for (const auto& entry : providers) {
            const auto& provider = entry.get_ref<const std::string&>();
            // During creation, two valid pairs may have no valid intermediate pair.
            // In an open project each click must preserve the other binding.
            const auto found = std::ranges::find_if(presets, [&](const Json& item) {
                const auto& next = item.at("bindings");
                return item.at("target") == "windows-x64" && next.at(slot).get_ref<const std::string&>() == provider &&
                    (creating || next.at(keep) == bindings.at(keep));
            });
            const bool available = found != presets.end();
            const bool selected = current == provider;
            const bool selectable = enabled && available;
            const auto id = std::format("{}.{}", key, provider_key(provider));
            const auto label = caption(provider);
            Json command;
            if (!creating && selectable && !selected) command = {{"op","profile"},{"preset",found->at("id")}};
            if (!toolbar && !first) ImGui::SameLine();
            first = false;
            ImGui::BeginDisabled(!selectable);
            bool pressed{};
            if (toolbar) {
                pressed = ImGui::Selectable(label.c_str(), selected);
            } else {
                if (selected) {
                    ImGui::PushStyleColor(ImGuiCol_Button, accent);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, aqua);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent);
                    ImGui::PushStyleColor(ImGuiCol_Text, inset);
                }
                pressed = ImGui::Button(label.c_str(), {std::max(1.f, width), ImGui::GetFrameHeight()});
                if (selected) ImGui::PopStyleColor(4);
            }
            ImGui::EndDisabled();
            record(id, label, selectable, command, selected, "radio");
            if (pressed && !selected && selectable) {
                if (creating) pending = provider;
                else submit(std::move(command));
            }
            if (selected || !(ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) ||
                              (ImGui::GetIO().NavVisible && ImGui::IsItemFocused()))) continue;
            if (!available) {
                ImGui::SetTooltip("현재 선택과 함께 사용할 수 없는 형식입니다.");
            } else {
                const auto* previous = creating ? preset_info(presets, new_choices_.preset()) : nullptr;
                const auto* proposed = &*found;
                if (creating) {
                    auto choice = new_choices_;
                    if (slot == std::string_view("camera.primary")) choice.camera = provider;
                    else choice.style = provider;
                    proposed = preset_info(presets, choice.preset());
                    if (!proposed || proposed->at("target") != "windows-x64") {
                        ImGui::SetTooltip("이 형식을 쓰려면 다른 렌더 또는 카메라를 선택해야 합니다.");
                        continue;
                    }
                }
                const auto& next = proposed->at("bindings");
                const auto& before = creating ? (previous ? previous->at("bindings") : next) : bindings;
                controls_.back()["bindings"] = next;
                controls_.back()["hide_local_head"] = hides_local_head(next);
                ImGui::SetNextWindowSize({std::min(474*s, ImGui::GetMainViewport()->Size.x * .94f), 0});
                if (ImGui::BeginTooltip()) {
                    tint(amber, std::format("{} 변경    /    {} → {}", title, caption(current), label));
                    if (next.at("camera.primary") != before.at("camera.primary") &&
                        (!creating || new_preview_.contains("parameters")))
                        controls_hint(labels, next, creating ? new_preview_.at("parameters") : parameters_);
                    binding_table(labels, before, next);
                    ImGui::EndTooltip();
                }
            }
        }
        if (toolbar) {
            ImGui::EndCombo();
            ImGui::EndDisabled();
            record(key, title, enabled, {}, current, "combo");
        }
        ImGui::PopID();
    };
    row("style", "렌더", "render.style", "camera.primary", new_choices_.style, compact ? 76 : 112);
    if (toolbar) ImGui::SameLine(0,8*s);
    row("camera", "카메라", "camera.primary", "render.style", new_choices_.camera, compact ? 86 : 134);
}

void Editor::role_choices(bool creating, const Json& bindings, const Json& parameters)
{
    const std::string id = creating ? "project.roles" : "settings.roles";
    const bool enabled = creating || can_configure();
    if (button(id.c_str(), "조작 모듈 선택", Glyph::none, enabled)) {
        pending_role_preset_.clear();
        ImGui::OpenPopup(id.c_str());
    }
    if (!ImGui::IsPopupOpen(id.c_str())) return;
    const auto* view = ImGui::GetMainViewport();
    const auto s = theme_.scale;
    const auto width = std::min(478*s, view->Size.x * .94f);
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Always, {.5f,.5f});
    ImGui::SetNextWindowSizeConstraints({width,0}, {width,view->Size.y * .92f});
    if (!ImGui::BeginPopup(id.c_str(), ImGuiWindowFlags_NoMove)) return;

    const auto& labels = document_.saved.at("labels");
    // Project inspection resolves these presets against the installed packages.
    // The camera contract requires control and aim to switch in the same edit.
    std::vector<const Json*> compatible;
    const Json* selected = nullptr;
    for (const auto& preset : document_.saved.at("presets")) {
        const auto& next = preset.at("bindings");
        if (preset.at("target") != "windows-x64" || next.at("render.style") != bindings.at("render.style") ||
            next.at("rules.main") != bindings.at("rules.main")) continue;
        compatible.push_back(&preset);
        if (preset.at("id") == pending_role_preset_) selected = &preset;
    }
    const auto current = [&]() -> const Json& { return selected ? selected->at("bindings") : bindings; };
    const auto caption = [&](const Json& providers, const char* slot) {
        const auto& name = providers.at(slot).get_ref<const std::string&>();
        return labels.value(name, name);
    };
    strong(theme_, "조작 모듈 선택");
    ImGui::TextWrapped("렌더와 게임 규칙은 유지됩니다. 조작과 기본 조준은 카메라에 맞춰 함께 바뀝니다.");
    const auto row = [&](const char* group, const char* title, const char* slot) {
        const auto key = std::format("{}.{}", id, group);
        const bool fixed = std::ranges::none_of(compatible, [&](const Json* option) {
            return option->at("bindings").at(slot) != current().at(slot);
        });
        const auto option_label = [&](const Json& next) {
            auto label = caption(next, slot);
            if (!fixed) label += "   ·   " + caption(next, "camera.primary");
            return label;
        };
        ImGui::PushID(key.c_str());
        ImGui::AlignTextToFramePadding();
        tint(ink, title);
        ImGui::SameLine(95*s);
        ImGui::SetNextItemWidth(-1);
        ImGui::BeginDisabled(fixed || !enabled);
        if (ImGui::BeginCombo("##provider", option_label(current()).c_str())) {
            for (const auto* preset : compatible) {
                const auto& next = preset->at("bindings");
                const auto& provider = next.at(slot).get_ref<const std::string&>();
                const auto& camera = next.at("camera.primary").get_ref<const std::string&>();
                const auto& name = preset->at("id").get_ref<const std::string&>();
                const auto label = option_label(next);
                const bool active = next == current();
                ImGui::PushID(name.c_str());
                if (ImGui::Selectable(label.c_str(), active)) {
                    pending_role_preset_ = name;
                    selected = preset;
                }
                record(std::format("{}.{}.{}", key, provider_key(provider), provider_key(camera)),
                       label, enabled, {}, active, "radio");
                controls_.back()["bindings"] = next;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        record(key, title, !fixed && enabled, {}, current().at(slot), "combo");
        if (fixed) {
            const auto reason = std::format("현재 조합에서 {} 모듈은 {}만 지원합니다.", title, caption(current(), slot));
            controls_.back()["disabled_reason"] = reason;
            ImGui::PushTextWrapPos(0);
            tint(muted, reason);
            ImGui::PopTextWrapPos();
        }
        ImGui::PopID();
    };
    row("control", "조작", "control.player");
    row("aim", "기본 조준", "aim.player");
    row("movement", "이동", "movement.player");
    ImGui::Separator();
    binding_table(labels, bindings, current());
    ImGui::PushTextWrapPos(0);
    controls_hint(labels, current(), parameters);
    if (parameters.contains("aim_mode") && parameters.at("aim_mode").at("value") == "movement")
        tint(muted, "이동 방향 조준을 유지하며 멈췄을 때 기본 조준을 사용합니다.");
    ImGui::PopTextWrapPos();
    const bool changed = enabled && selected && current() != bindings;
    Json command;
    if (!creating && changed) command = {{"op","profile"},{"preset",pending_role_preset_}};
    if (button((id + ".apply").c_str(), "선택 적용", Glyph::none, changed, command, true)) {
        if (creating) new_choices_.camera = current().at("camera.primary").get<std::string>();
        ImGui::CloseCurrentPopup();
    }
    controls_.back()["bindings"] = current();
    controls_.back()["hide_local_head"] = hides_local_head(current());
    ImGui::SameLine();
    if (button((id + ".cancel").c_str(), "취소", Glyph::none)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Editor::project_setup()
{
    const auto& saved = document_.saved;
    const auto& presets = saved.at("presets");
    if (pending_new_) {
        pending_new_ = false;
        new_name_.clear();
        new_error_.clear();
        new_choices_ = {};
        new_wiki_ = {};
        new_wiki_.enabled = true;
        new_wiki_.share = true;
        new_overrides_.clear();
        preview_preset_.clear();
        field_edits_.clear();
        if (!presets.empty() && !preset_info(presets, new_choices_.preset())) {
            const auto& bindings = presets.front().at("bindings");
            new_choices_ = {bindings.at("render.style").get<std::string>(),bindings.at("camera.primary").get<std::string>()};
        }
        ImGui::OpenPopup("새 프로젝트");
    }
    auto* view = ImGui::GetMainViewport();
    const auto s = theme_.scale;
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Always, {.5f,.5f});
    const auto width = std::min(544*s, view->Size.x * .96f);
    ImGui::SetNextWindowSizeConstraints({width,0}, {width,view->Size.y * .94f});
    if (!ImGui::BeginPopupModal("새 프로젝트", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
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
    wiki_options(new_wiki_, true);
    ImGui::Separator();
    module_choices(ChoiceArea::project);
    const auto selection = new_choices_.preset();
    const auto* preset = preset_info(presets, selection);
    const bool available = preset && preset->at("target") == "windows-x64";
    if (available && (preview_preset_ != selection || preview_overrides_ != new_overrides_)) {
        preview_preset_ = selection;
        preview_overrides_ = new_overrides_;
        preview_error_.clear();
        try {
            new_preview_ = commands::preview_project(preset_file(selection), catalog_, new_overrides_);
        } catch (const std::exception& error) {
            preview_error_ = error.what();
        }
    }
    const bool ready = available && preview_error_.empty();
    ImGui::SeparatorText("조작과 모듈 구성");
    if (ready) {
        const auto& order = new_preview_.at("activation_order");
        const auto& bindings = preset->at("bindings");
        const auto& parameters = new_preview_.at("parameters");
        controls_hint(saved.at("labels"), bindings, parameters);
        tint(aqua, std::format("선택 모듈 {}개 · 의존성 및 충돌 검사 통과", order.size()));
        if (ImGui::GetContentRegionAvail().x >= 445*s) ImGui::SameLine();
        role_choices(true, bindings, parameters);
        const bool expand = ImGui::TreeNode("모듈 세부 설정");
        record("project.details", "모듈 세부 설정", true, {}, expand, "section");
        controls_.back()["activation_order"] = order;
        if (expand) {
            if (ImGui::BeginChild("project-fields", {0, std::min(345*s, view->Size.y * .34f)}))
                game_settings(parameters, true);
            ImGui::EndChild();
            ImGui::TreePop();
        }
        if (ImGui::TreeNode("연결과 활성화 순서")) {
            binding_table(saved.at("labels"), bindings, bindings);
            unsigned i = 1;
            for (const auto& item : order) ImGui::Text("%02u   %s", i++, item.get_ref<const std::string&>().c_str());
            ImGui::TreePop();
        }
    } else {
        tint(red, "이 조합으로 프로젝트를 만들 수 없습니다.");
        if (available && !preview_error_.empty()) {
            ImGui::TextWrapped("%s", preview_error_.c_str());
            if (ImGui::Button("모듈 설정 초기화")) {
                new_overrides_.clear();
                preview_preset_.clear();
            }
        }
        if (const auto* issue = preset_info(saved.at("unavailable"), selection))
            ImGui::TextWrapped("%s   %s", issue->at("code").get_ref<const std::string&>().c_str(),
                               issue->at("message").get_ref<const std::string&>().c_str());
    }
    ImGui::Separator();
    const bool wiki_ready = !new_wiki_.enabled || !new_wiki_.external ||
        (!new_wiki_.directory.empty() && fs::u8path(new_wiki_.directory).is_absolute());
    const bool valid = wiki_ready && ready && preview_overrides_ == new_overrides_ && !new_name_.empty() && new_error_.empty() && can_edit() && !dirty_ && !assistant_.valid();
    if (button("project.create", "프로젝트 만들기", Glyph::plus, valid, {}, true)) {
        new_error_ = name_error(workspace_, new_name_);
        if (new_error_.empty()) {
            start_work("create", workspace_ / fs::u8path(new_name_), selection, new_preview_.at("changes"), {}, &new_wiki_);
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    // A nested combo or role picker consumes Escape before the wizard.
    const bool cancel = !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && ImGui::Shortcut(ImGuiKey_Escape);
    if (button("project.cancel", "취소", Glyph::none) || cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Editor::parameter_row(const std::string& key, const Json& field, bool creating, bool inspector)
{
    const auto& current = field.at("value");
    const auto& initial = field.at("default");
    const auto& label = field.at("label").get_ref<const std::string&>();
    const auto& type = field.at("type").get_ref<const std::string&>();
    const auto id = (creating ? "project." : inspector ? "combat." : "settings.") + key;
    const auto s = theme_.scale;
    const bool enabled = (creating || (inspector ? can_edit() : can_configure())) && field.at("enabled") == true;
    const auto command = [&](const Json& value) {
        if (creating || !enabled || value == current) return Json{};
        return Json{{"op","profile"},{"fields",{{key,value}}}};
    };
    const auto commit = [&](const Json& value) {
        if (!enabled || value == current) return;
        if (!creating) submit(command(value));
        else new_overrides_[key] = value;
    };
    const auto annotate = [&] {
        auto& item = controls_.back();
        item["owner"] = field.at("owner");
        if (!enabled) item["disabled_reason"] = field.at("enabled") == false ? field.at("reason") : Json("현재 변경할 수 없습니다.");
        if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) return;
        if (ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 360*s);
            tint(aqua, label);
            if (field.at("enabled") == false) tint(amber, field.at("reason").get<std::string>());
            tint(ink, field.at("description").get<std::string>());
            if (field.contains("min")) tint(muted, std::format("범위 {} ~ {} {}   /   기본값 {} {}",
                field.at("min").dump(), field.at("max").dump(), field.at("unit").get<std::string>(),
                initial.dump(), field.at("unit").get<std::string>()));
            tint(muted, field.at("owner").get<std::string>());
            if (!field.at("dependencies").empty()) {
                std::string required;
                for (const auto& dep : field.at("dependencies")) {
                    const auto& name = dep.at("id").get_ref<const std::string&>();
                    if (!required.empty()) required += ", ";
                    required += document_.saved.at("labels").value(name, name);
                }
                tint(muted, "필수 모듈   " + required);
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    };

    ImGui::PushID(id.c_str());
    ImGui::AlignTextToFramePadding();
    tint(inspector ? muted : ink, label);
    const auto label_width = ImGui::GetItemRectSize().x;
    if (inspector || ImGui::GetContentRegionAvail().x >= std::max(200*s, label_width + 135*s))
        ImGui::SameLine(0, inspector ? 8*s : std::max(6*s, 89*s - label_width));

    const auto width = ImGui::GetContentRegionAvail().x;
    const bool number = type == "number" || type == "integer";
    const bool reset = number && !inspector;
    ImGui::BeginDisabled(!enabled);
    if (number) {
        const auto editing = field_edits_.contains(id) ? field_edits_.at(id) : current;
        ImGui::SetNextItemWidth(std::max(1.f, width - (reset ? 64*s + ImGui::GetStyle().ItemSpacing.x : 0.f)));
        const auto step = field.at("step").get<float>();
        std::string format = type == "integer" ? "%d" : number_format(field, editing.get<double>());
        const auto& unit = field.at("unit").get_ref<const std::string&>();
        if (!unit.empty()) format += ' ';
        for (const char ch : unit) {
            if (ch == '%') format += '%';
            format += ch;
        }
        Json next;
        if (type == "integer") {
            auto value = editing.get<int>();
            ImGui::DragInt("##value", &value, step, field.at("min").get<int>(), field.at("max").get<int>(),
                           format.c_str(), ImGuiSliderFlags_AlwaysClamp);
            next = value;
        } else {
            auto value = editing.get<double>();
            const auto min = field.at("min").get<double>(), max = field.at("max").get<double>();
            ImGui::DragScalar("##value", ImGuiDataType_Double, &value, step, &min, &max, format.c_str(),
                              ImGuiSliderFlags_AlwaysClamp);
            next = value;
        }
        if (ImGui::IsItemActive()) {
            field_edits_[id] = next;
            if (!creating) modifying_ = true;
        } else field_edits_.erase(id);
        if (ImGui::IsItemDeactivatedAfterEdit()) commit(next);
        record(id, label, enabled, {}, next, type);
    } else if (type == "enum") {
        const auto caption = [&](const Json& choice) {
            if (choice.contains("binding")) {
                const auto& slot = choice.at("binding").get_ref<const std::string&>();
                const auto* preset = creating ? preset_info(document_.saved.at("presets"), new_choices_.preset()) : nullptr;
                const auto& bindings = preset ? preset->at("bindings") : draft().project.at("bindings");
                const auto owner = bindings.value(slot, slot);
                return document_.saved.at("labels").value(owner, owner);
            }
            return choice.at("label").get<std::string>();
        };
        const auto& choices = field.at("options");
        const auto selected = std::ranges::find_if(choices, [&](const Json& option) { return option.at("value") == current; });
        ImGui::SetNextItemWidth(-1);
        const auto caption_text = selected == choices.end() ? current.dump() : caption(*selected);
        if (ImGui::BeginCombo("##value", caption_text.c_str())) {
            for (const auto& option : choices) {
                const auto& next = option.at("value");
                const auto title = caption(option);
                ImGui::PushID(next.get_ref<const std::string&>().c_str());
                if (ImGui::Selectable(title.c_str(), next == current)) commit(next);
                record(id + "." + next.get<std::string>(), title, enabled, command(next), next == current, "radio");
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        record(id, label, enabled, {}, current, "combo");
    } else {
        auto checked = current.get<bool>();
        if (ImGui::Checkbox(checked ? "활성화###value" : "비활성화###value", &checked)) commit(checked);
        record(id, label, enabled, command(!current.get<bool>()), current, "boolean");
    }
    ImGui::EndDisabled();
    annotate();
    if (reset) {
        ImGui::SameLine();
        const auto reset_id = (creating ? "project.reset." : "reset.") + key;
        const bool available = enabled && current != initial;
        ImGui::BeginDisabled(!available);
        if (ImGui::Button("기본값", {64*s, ImGui::GetFrameHeight()})) commit(initial);
        ImGui::EndDisabled();
        record(reset_id, "기본값", available, command(initial));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("기본값으로 복원");
    }
    ImGui::PopID();
}

void Editor::game_settings(const Json& parameters, bool creating)
{
    const auto s = theme_.scale;
    const float width = ImGui::GetContentRegionAvail().x / s;
    const int columns = creating || width < 590 ? 1 : width < 900 ? 2 : 3;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {8*s, 3*s});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {7*s, 4*s});
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, {13*s, 2*s});
    ImGui::PushStyleColor(ImGuiCol_Header, color(IM_COL32(44,57,70,255)));
    const bool compact = !creating && ImGui::GetContentRegionAvail().y < 175*s;
    std::map<std::string, std::vector<std::string>> groups;
    for (const auto& [key, field] : parameters.items())
        groups[field.at("group").get<std::string>()].push_back(key);
    const auto section = [&](const std::string& name, std::string_view role = {}) {
        const auto it = groups.find(name);
        if (it == groups.end() && role.empty()) return;
        const bool show = (compact && !role.empty()) || ImGui::CollapsingHeader(name.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
        if (show) {
            if (!role.empty()) module_choices(ChoiceArea::settings, false, role);
            if (it != groups.end()) {
                auto& keys = it->second;
                std::sort(keys.begin(), keys.end(), [&](const auto& a, const auto& b) {
                    const auto& left = parameters.at(a).at("order");
                    const auto& right = parameters.at(b).at("order");
                    return left == right ? a < b : left < right;
                });
                for (const auto& key : keys) parameter_row(key, parameters.at(key), creating);
            }
        }
        if (it != groups.end()) groups.erase(it);
    };
    const bool table = columns > 1 && ImGui::BeginTable("module-groups", columns, ImGuiTableFlags_BordersInnerV |
                                       ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_SizingStretchProp);
    if (table) {
        ImGui::TableSetupColumn("시점", ImGuiTableColumnFlags_WidthStretch, 1.17f);
        ImGui::TableSetupColumn("입력", ImGuiTableColumnFlags_WidthStretch, 1.f);
        if (columns == 3) ImGui::TableSetupColumn("규칙", ImGuiTableColumnFlags_WidthStretch, 1.f);
        ImGui::TableNextColumn();
    }
    section("렌더링", creating ? "" : "render.style");
    section("카메라", creating ? "" : "camera.primary");
    if (table) ImGui::TableNextColumn();
    section("조작");
    const auto hint = [&] {
        ImGui::PushTextWrapPos(0);
        controls_hint(document_.saved.at("labels"), draft().project.at("bindings"), parameters);
        ImGui::PopTextWrapPos();
    };
    if (table && columns == 3) {
        ImGui::Spacing();
        hint();
        ImGui::TableNextColumn();
    }
    section("게임플레이");
    if (table) ImGui::EndTable();
    if (!creating && (!table || columns != 3)) hint();
    // Fields in groups contributed by new packages need no Studio-specific renderer.
    while (!groups.empty()) section(groups.begin()->first);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

std::string Editor::project_name_error(const std::string& name) const
{
    return name_error(workspace_, name);
}

void Editor::modules_panel()
{
    if (const auto* game = native_game()) return native_settings(*game);
    const auto s = theme_.scale;
    const auto& saved = document_.saved;
    const auto& labels = saved.at("labels");
    const auto& bindings = draft().project.at("bindings");
    const auto& order = draft().activation_order;
    const auto evidence = verification();
    const bool verified = evidence.at("verified");
    const bool live = evidence.at("source") == "live";
    strong(theme_, "프로젝트 설정");
    ImGui::SameLine();
    badge(verified ? (live ? "DX12 실행 중" : "DX12 실행 확인") : unsaved() ? "저장 전" : "실행 검증 대기", verified ? aqua : muted);
    if (verified && ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        ImGui::Text("windows-x64   /   r%llu   /   %s", static_cast<unsigned long long>(revision()),
            evidence.at("profile").get_ref<const std::string&>().c_str());
        ImGui::Text("%s   ·   %s 프레임", evidence.at("adapter").get_ref<const std::string&>().c_str(),
            evidence.at("submitted_frames").dump().c_str());
        ImGui::Text("빌드   %s", evidence.at("build_id").get_ref<const std::string&>().c_str());
        ImGui::EndTooltip();
    }
    if (ImGui::GetContentRegionAvail().x > 354*s) ImGui::SameLine();
    role_choices(false, bindings, parameters_);
    if (ImGui::GetContentRegionAvail().x > 330*s) {
        ImGui::SameLine();
        tint(muted, play_.active() ? "플레이 중 변경 시 현재 라운드를 복원합니다." : "Ctrl+S  저장 및 검증     Ctrl+Z  실행 취소");
    }
    ImGui::Separator();
    game_settings(parameters_);
    if (ImGui::CollapsingHeader("현재 연결")) binding_table(labels, bindings, bindings);
    for (const auto& issue : saved.at("unavailable"))
        ImGui::TextWrapped("%s", (issue.at("id").get<std::string>() + "   " + issue.at("code").get<std::string>() +
            "   " + issue.at("message").get<std::string>()).c_str());
    const auto& installed = saved.at("installed");
    if (!ImGui::CollapsingHeader(std::format("설치됨 {}   /   선택됨 {}   /   연결된 역할 {}###packages",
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
        else tint(verified ? aqua : sky, std::format("{:02}   {}", 1 + std::distance(order.begin(), selected),
            verified ? "검증됨" : "선택됨"));
        ImGui::TableNextColumn();
        for (const auto& [slot, owner] : bindings.items()) if (owner == item) tint(aqua, labels.value(slot, slot));
    }
    ImGui::EndTable();
}
}
