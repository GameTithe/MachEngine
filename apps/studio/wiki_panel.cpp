#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include "style.hpp"
#include "game_project.hpp"

#include <imgui_stdlib.h>
#include <algorithm>
#include <format>
#include <utility>

namespace maha::studio {
using namespace ui;

namespace {
struct Grade {
    const char* key;
    const char* label;
    ImU32 shade;
};
constexpr Grade grades[] = {{"match", "일치", accent}, {"missing", "미구현", red},
    {"mismatch", "불일치", amber}, {"review", "확인 필요", sky}, {"engine", "엔진 요청", violet}};
constexpr auto wiki_window = "프로젝트 Wiki###wiki.big";

void wrapped(ImU32 shade, const std::string& text)
{
    ImGui::PushTextWrapPos(0);
    tint(shade, text);
    ImGui::PopTextWrapPos();
}

void preview(Theme& theme, const std::string& body)
{
    // Keep source notes verbatim. Give headings in generated pages the editor's own typography.
    for (std::size_t pos = 0; pos < body.size();) {
        const auto end = body.find('\n', pos);
        const auto line = body.substr(pos, end - pos);
        if (line.starts_with("## ") || line.starts_with("# ")) {
            gap(3*theme.scale);
            ImGui::PushFont(theme.bold, 0);
            wrapped(line.starts_with("## ") ? sky : accent, line.substr(line.find(' ') + 1));
            ImGui::PopFont();
        } else if (!line.empty()) wrapped(line.starts_with("- ") ? ink : muted, line);
        else gap(1*theme.scale);
        if (end == std::string::npos) break;
        pos = end + 1;
    }
}

const std::string& text(const Json& data, const char* key)
{
    return data.at(key).get_ref<const std::string&>();
}
}

void Editor::wiki_options(WikiOptions& options, bool creating)
{
    const auto s = theme_.scale;
    const auto check = [&](const char* key, const char* label, bool& flag) {
        ImGui::Checkbox(label, &flag);
        record(key, label, true, {}, flag, "checkbox");
    };
    if (creating) {
        const static auto version = engine_version().at("version").get<std::string>();
        ImGui::SeparatorText("게임 프로젝트");
        tint(muted, "엔진  " + version);
        ImGui::SameLine();
        check("project.git", "Git 저장소 만들기", options.git);
        check("project.wiki", "Obsidian 연동", options.enabled);
        if (!options.enabled) return;
        ImGui::SameLine();
    }
    if (ImGui::RadioButton("새 Wiki", !options.external)) {
        options.external = false;
        options.directory.clear();
    }
    record("wiki.new", "프로젝트의 Wiki 폴더", true, {}, !options.external, "radio");
    ImGui::SameLine();
    if (ImGui::RadioButton("기존 기획서", options.external)) {
        options.external = true;
        options.share = false;
    }
    record("wiki.existing", "기존 기획서", true, {}, options.external, "radio");
    if (options.external) {
        ImGui::SetNextItemWidth(std::max(80*s, ImGui::GetContentRegionAvail().x - 118*s));
        ImGui::InputTextWithHint("##wiki_folder", "이 게임의 기획서 폴더 경로", &options.directory);
        if (!options.directory.empty()) private_wiki_frame_ = true;
        record("wiki.directory", "기획서 폴더", true, {}, {}, "text");
        ImGui::SameLine();
        if (button("wiki.browse", "폴더 찾기", Glyph::folder)) wiki_browse(options);
        wrapped(muted, "볼트 안에서 이 게임 전용 폴더를 선택하세요. 원문을 보존하고 MachStudio 폴더에 기록합니다.");
    } else if (!creating) {
        wrapped(muted, "게임의 Wiki 폴더를 만들거나 다시 연결합니다. Obsidian에서 이 폴더를 볼트로 열 수 있습니다.");
    }
    check("wiki.automatic", "저장 시 자동 기록", options.automatic);
    if (ImGui::GetContentRegionAvail().x > 416*s) ImGui::SameLine();
    check("wiki.share", "Codex와 MCP에 관련 문서 제공", options.share);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("AI 요청 시 관련 내용이 Codex로 전송됩니다. 연결된 MCP 클라이언트가 프로젝트 문서를 읽고 개발 메모를 쓸 수 있습니다.");
}

void Editor::wiki_panel()
{
    if (!ImGui::IsPopupOpen(wiki_window)) return wiki_contents(false);
    const auto* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(),ImGuiCond_Always,{.5f,.5f});
    ImGui::SetNextWindowSize({std::min(1320*theme_.scale,view->Size.x*.94f),view->Size.y*.88f});
    if (ImGui::BeginPopupModal(wiki_window,nullptr,ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoResize)) {
        wiki_contents(true);
        ImGui::EndPopup();
    }
}

void Editor::wiki_contents(bool expanded)
{
    const auto s = theme_.scale;
    const auto width = ImGui::GetContentRegionAvail().x;
    const bool connected = wiki_.value("connected", false);
    if (connected && !wiki_.value("share",false)) private_wiki_frame_ = true;
    const bool available = wiki_tasks_.empty() && !assistant_.valid() && !closing_ && !busy();
    const bool configure = available && can_edit() && !unsaved();
    const auto read_note = [&](const Json& id, int offset = 0, int line = 0, std::string hash = {}) {
        Json action{{"op","panel"},{"query",{{"op","read"},{"id",id},{"offset",offset}}},{"search",wiki_search_}};
        if (line) action.update({{"line",line},{"hash",std::move(hash)}});
        wiki_queue(std::move(action), "read");
    };

    const bool restore = std::exchange(wiki_restore_tab_,false);
    const auto select = [&](WikiTab tab) {
        return restore && wiki_tab_ == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    };
    if (expanded) {
        if (button("wiki.collapse","패널로 돌아가기",Glyph::cross) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            wiki_restore_tab_ = true;
            ImGui::CloseCurrentPopup();
        }
    } else if (button("wiki.expand","넓게 보기",Glyph::scale)) {
        wiki_restore_tab_ = true;
        ImGui::OpenPopup(wiki_window);
    }
    ImGui::SameLine();
    if (!wiki_tasks_.empty()) tint(sky, "문서 확인 중");
    else if (!connected) tint(muted, "연결 안 됨");
    else if (wiki_.value("paused", false)) tint(amber, "자동 기록 꺼짐");
    else tint(accent, std::format("문서 {}개  ·  r{}", wiki_.value("notes",0), wiki_.value("revision",0)));
    if (connected) {
        if (width >= 500*s) ImGui::SameLine();
        if (button("wiki.sync","지금 동기화",Glyph::reload,available)) wiki_queue({{"op","manual"}}, "sync");
        ImGui::SameLine();
        if (button("wiki.folder","폴더 열기",Glyph::folder,available)) {
            const auto folder = fs::u8path(text(wiki_, "directory"));
            std::error_code ec;
            if (!fs::is_directory(folder, ec) ||
                reinterpret_cast<INT_PTR>(ShellExecuteW(static_cast<HWND>(window_), L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
                wiki_error_ = "폴더를 열 수 없습니다. 연결 경로를 확인하세요.";
        }
        if (width > 760*s && wiki_.contains("last")) {
            ImGui::SameLine();
            tint(muted, wiki_.value("last",""));
        }
    }
    if (!wiki_error_.empty()) wrapped(red, wiki_error_);
    if (wiki_.contains("warnings")) for (const auto& line : wiki_.at("warnings")) wrapped(amber, line.get<std::string>());
    if (unsaved()) wrapped(amber, "아직 저장하지 않은 변경은 포함하지 않습니다.");
    if (wiki_.value("checking", false)) return;
    if (!ImGui::BeginTabBar("##wiki.tabs")) return;
    if (connected && ImGui::BeginTabItem("기획 대조",nullptr,wiki_focus_audit_ ? ImGuiTabItemFlags_SetSelected : select(WikiTab::audit))) {
        wiki_focus_audit_ = false;
        if (!restore) wiki_tab_ = WikiTab::audit;
        if (wiki_.contains("counts")) {
            const auto& counts = wiki_.at("counts");
            const auto total = wiki_.value("total", 0);
            bool reset_scroll = false;
            if (!wiki_filter_.empty() && !counts.value(wiki_filter_, 0)) {
                wiki_filter_.clear();
                wiki_first_ = 0;
            }
            const auto cols = width < 450*s ? 2 : 5;
            if (ImGui::BeginTable("wiki.counts", cols, ImGuiTableFlags_SizingStretchSame)) {
                for (const auto& grade : grades) {
                    ImGui::TableNextColumn();
                    const auto count = counts.value(grade.key, 0);
                    const bool chosen = wiki_filter_ == grade.key;
                    const auto label = std::format("{}  {}", grade.label, count);
                    ImGui::PushStyleColor(ImGuiCol_Text, grade.shade);
                    if (ImGui::Selectable(label.c_str(), chosen, count ? 0 : ImGuiSelectableFlags_Disabled)) {
                        wiki_filter_ = chosen ? "" : grade.key;
                        wiki_first_ = 0;
                        reset_scroll = true;
                    }
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", chosen ? "전체 조건 표시" : "이 판정만 표시");
                    record(std::string("wiki.filter.") + grade.key, grade.label, count > 0, {}, chosen, "radio");
                }
                ImGui::EndTable();
            }
            constexpr int page = 40;
            const int rows = wiki_filter_.empty() ? total : counts.value(wiki_filter_,0);
            if (wiki_first_ >= rows) wiki_first_ = 0;
            if (rows > page) {
                if (button("wiki.prev","이전",Glyph::none,wiki_first_ > 0)) {
                    wiki_first_ -= page;
                    reset_scroll = true;
                }
                ImGui::SameLine();
                if (button("wiki.more","다음",Glyph::arrow,wiki_first_ + page < rows)) {
                    wiki_first_ += page;
                    reset_scroll = true;
                }
                ImGui::SameLine();
                tint(muted,std::format("{}–{} / {}",wiki_first_ + 1,std::min(wiki_first_ + page,rows),rows));
            }
            if (total == 0) {
                wrapped(muted, "기획서에 체크리스트를 적으면 저장한 게임과 대조합니다. 판정 규칙이 없는 항목은 직접 확인합니다.");
                wrapped(sky, "- [ ] 이동 속도 5 m/s\n- [ ] 공격력 17\n- [ ] 카메라 3인칭");
            } else if (ImGui::BeginTable("wiki.audit", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY, {0,std::max(82*s, ImGui::GetContentRegionAvail().y - (wiki_.value("truncated",false) ? 24*s : 0))})) {
                if (reset_scroll) ImGui::SetScrollY(0);
                ImGui::TableSetupColumn("판정", ImGuiTableColumnFlags_WidthFixed, 82*s);
                ImGui::TableSetupColumn("수용 조건", ImGuiTableColumnFlags_WidthStretch, 1.1f);
                ImGui::TableSetupColumn("확인 근거", ImGuiTableColumnFlags_WidthStretch, 1.5f);
                ImGui::TableSetupScrollFreeze(0,1);
                ImGui::TableHeadersRow();
                int row = 0, matching = 0;
                for (const auto& item : wiki_.at("items")) {
                    ++row;
                    if (!wiki_filter_.empty() && item.at("status") != wiki_filter_) continue;
                    if (++matching <= wiki_first_) continue;
                    if (matching > wiki_first_ + page) break;
                    ImGui::TableNextColumn();
                    for (const auto& grade : grades) if (item.at("status") == grade.key) tint(grade.shade, grade.label);
                    ImGui::TableNextColumn();
                    if (item.contains("source")) {
                        const auto line = item.at("line").get<int>();
                        const auto key = "wiki.source." + std::to_string(row);
                        const auto& title = text(item,"title");
                        ImGui::PushID(row);
                        const auto pos = ImGui::GetCursorScreenPos();
                        const auto width_left = std::max(12*s, ImGui::GetContentRegionAvail().x);
                        const auto height = ImGui::CalcTextSize(title.c_str(), nullptr, false, width_left).y;
                        if (ImGui::Selectable("##source",false,available ? 0 : ImGuiSelectableFlags_Disabled,{width_left,height})) {
                            read_note(item.at("source"),0,line,item.value("hash",""));
                            wiki_focus_note_ = true;
                        }
                        ImGui::GetWindowDrawList()->AddText(nullptr,0,pos,sky,title.c_str(),nullptr,width_left);
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("기획서 열기 · %s · %d행", text(item,"source").c_str(),line);
                        record(key,"기획서 원문 열기",available);
                        ImGui::PopID();
                    } else wrapped(ink, text(item,"title"));
                    ImGui::TableNextColumn();
                    wrapped(muted, text(item,"reason"));
                }
                ImGui::EndTable();
            }
            if (wiki_.value("truncated",false)) wrapped(amber, "일부 조건만 집계했습니다. 기획 대조 노트를 확인하세요.");
        }
        ImGui::EndTabItem();
    }
    if (connected && ImGui::BeginTabItem("노트 탐색",nullptr,wiki_focus_note_ ? ImGuiTabItemFlags_SetSelected : select(WikiTab::notes))) {
        wiki_focus_note_ = false;
        if (!restore) wiki_tab_ = WikiTab::notes;
        ImGui::SetNextItemWidth(std::min(310*s,std::max(90*s,width - 84*s)));
        const bool enter = ImGui::InputTextWithHint("##wiki.query","노트 제목, 본문 또는 태그", &wiki_search_, ImGuiInputTextFlags_EnterReturnsTrue);
        record("wiki.search","노트 검색어",true,{},{}, "text");
        ImGui::SameLine();
        if (button("wiki.find","검색",Glyph::list,available) || (enter && available) || (wiki_hits_.is_null() && available && wiki_error_.empty())) {
            wiki_queue({{"op","panel"},{"query",{{"op","search"},{"query",wiki_search_},{"limit",32}}}}, "search");
        }
        if (width > 610*s) ImGui::SameLine();
        if (button("wiki.map","프로젝트 지도",Glyph::arrow,available)) read_note("MachStudio/프로젝트 지도");
        ImGui::SameLine();
        if (button("wiki.history","개발 이력",Glyph::list,available)) read_note("MachStudio/06 변경 이력/개발 이력");
        const bool split = width >= 460*s;
        if (ImGui::BeginChild("##wiki.list", {split ? std::clamp(width*.32f,165*s,320*s) : 0,split ? 0.f : 90*s}, ImGuiChildFlags_Borders)) {
            if (wiki_hits_.is_array() && wiki_hits_.empty()) tint(muted, "일치하는 노트가 없습니다.");
            ImGui::BeginDisabled(!available);
            for (const auto& hit : wiki_hits_) {
                const auto& id = text(hit, "id");
                ImGui::PushID(id.c_str());
                if (ImGui::Selectable(text(hit,"title").c_str(), wiki_note_.is_object() && wiki_note_.at("id") == id))
                    read_note(id);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", id.c_str());
                ImGui::PopID();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndChild();
        if (split) ImGui::SameLine();
        if (ImGui::BeginChild("##wiki.preview", {0,0}, ImGuiChildFlags_Borders)) {
            if (!wiki_note_.is_object()) wrapped(muted,"노트를 선택해 연결 관계와 내용을 읽어 보세요.");
            else {
                if (wiki_scroll_top_) {
                    ImGui::SetScrollY(0);
                    wiki_scroll_top_ = false;
                }
                if (wiki_note_.contains("line")) {
                    tint(accent, std::format("{}  ·  {}행", text(wiki_note_,"id"), wiki_note_.at("line").get<int>()));
                    ImGui::SameLine();
                    if (button("wiki.full","원문 전체",Glyph::list,available)) read_note(wiki_note_.at("id"));
                    wrapped(sky, text(wiki_note_,"selected"));
                } else tint(accent, text(wiki_note_,"id"));
                if (wiki_graph_.is_object() && wiki_graph_.at("nodes").size() > 1 &&
                    (expanded || ImGui::CollapsingHeader("연결된 노트"))) {
                    ImGui::BeginDisabled(!available);
                    for (const auto& node : wiki_graph_.at("nodes")) {
                        if (node.at("id") == wiki_note_.at("id")) continue;
                        ImGui::PushID(text(node,"id").c_str());
                        if (ImGui::SmallButton(text(node,"title").c_str())) read_note(node.at("id"));
                        ImGui::PopID();
                        if (ImGui::GetContentRegionAvail().x > 220*s && ImGui::GetItemRectMax().x < ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - 180*s)
                            ImGui::SameLine();
                    }
                    ImGui::EndDisabled();
                    ImGui::NewLine();
                }
                ImGui::Separator();
                if (wiki_note_.value("managed",false)) preview(theme_,text(wiki_note_,"body"));
                else wrapped(ink, text(wiki_note_,"body"));
                if (!wiki_note_.at("next").is_null() && button("wiki.next","다음 내용",Glyph::arrow,available))
                    read_note(wiki_note_.at("id"),wiki_note_.at("next").get<int>());
            }
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("연결과 버전", nullptr, select(WikiTab::settings))) {
        if (!restore) wiki_tab_ = WikiTab::settings;
        if (connected) {
            private_wiki_frame_ = true;
            wrapped(muted, text(wiki_, "directory"));
            auto auto_write = wiki_.value("automatic",false), share = wiki_.value("share",false);
            ImGui::BeginDisabled(!available);
            bool changed = ImGui::Checkbox("저장 시 자동 기록",&auto_write);
            record("wiki.automatic","저장 시 자동 기록",available,{},auto_write,"checkbox");
            if (width > 470*s) ImGui::SameLine();
            changed |= ImGui::Checkbox("Codex와 MCP에 관련 문서 제공",&share);
            record("wiki.share","AI 문서 참조",available,{},share,"checkbox");
            ImGui::EndDisabled();
            if (changed) wiki_queue({{"op","settings"},{"automatic",auto_write},{"share",share}}, "sync");
            if (share) wrapped(muted, "AI 요청 시 관련 내용을 Codex에 전송합니다. MCP는 노트를 읽고 개발 메모를 작성할 수 있습니다.");
            if (button("wiki.detach","연결 해제",Glyph::none,available,{},false,0,"문서는 삭제하지 않습니다."))
                wiki_queue({{"op","detach"}}, "detach");
        } else {
            ImGui::BeginDisabled(!configure);
            wiki_options(link_wiki_, false);
            ImGui::EndDisabled();
            const bool valid = !link_wiki_.external || (!link_wiki_.directory.empty() && fs::u8path(link_wiki_.directory).is_absolute());
            if (button("wiki.attach","Wiki 연결",Glyph::folder,configure && valid,{},true))
                wiki_queue(link_wiki_.attachment(), "attach");
            if (!configure) wrapped(muted, "플레이를 멈추고 작업을 저장하면 연결할 수 있습니다.");
            if (!wiki_error_.empty() && button("wiki.forget","이전 연결 해제",Glyph::none,available))
                wiki_queue({{"op","detach"}}, "detach");
        }
        ImGui::SeparatorText("게임 프로젝트");
        const auto& actual = game_project_.at("engine");
        const auto& pin = game_project_.at("pinned");
        const auto& status = game_project_.at("status");
        wrapped(muted, "실행 엔진  " + text(actual,"version") + (game_project_.at("git") == true ? "    ·    독립 Git" : "    ·    로컬 폴더"));
        if (status == "current") tint(accent, "게임에 기록된 버전과 같습니다.");
        else if (status == "invalid") wrapped(red, "engine.maha.json 형식을 확인해 주세요.");
        else {
            wrapped(amber, pin.is_object() ? "게임에 기록된 엔진  " + text(pin,"version") : "아직 엔진 버전을 기록하지 않았습니다.");
            if (button("wiki.pin","현재 버전 기록",Glyph::save,configure)) {
                try {
                    update_engine_pin(document_.root, text(game_project_,"pin_hash"), text(document_.base.document,"project_id"));
                    game_project_ = game_project_info(document_.root);
                    if (connected) wiki_queue({{"op","sync"}}, "pin");
                    touch();
                } catch (const std::exception& e) { fail(e); }
            }
            wrapped(muted, "버전 기록만 갱신합니다. 설치된 엔진은 바뀌지 않습니다.");
        }
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}
}
