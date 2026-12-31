#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "style.hpp"
#include "asset_process.hpp"
#include "engine/commands/prefab.hpp"
#include <imgui_stdlib.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <numbers>
#include <set>
#include <ranges>
#include <windows.h>

namespace maha::studio {
using namespace ui;

namespace {
float available() { return ImGui::GetContentRegionAvail().x; }
const char* id_of(const Json& entity) { return entity.at("id").get_ref<const std::string&>().c_str(); }

std::array<float, 4> to_display(const Json& input, bool rotation)
{
    std::array<float,4> values{};
    if (!rotation) {
        for (std::size_t i = 0; i < input.size(); ++i) values.at(i) = input[i].get<float>();
        return values;
    }
    const auto x = input[0].get<double>(), y = input[1].get<double>();
    const auto z = input[2].get<double>(), w = input[3].get<double>();
    const auto deg = 180 / std::numbers::pi;
    values[0] = float(deg * std::atan2(2*(w*x + y*z), 1 - 2*(x*x + y*y)));
    values[1] = float(deg * std::asin(std::clamp(2*(w*y - z*x),-1.0,1.0)));
    values[2] = float(deg * std::atan2(2*(w*z + x*y), 1 - 2*(y*y + z*z)));
    return values;
}

Json to_source(const std::array<float,4>& v, std::string_view field)
{
    if (field == "color") return v;
    if (field != "rotation") return {v[0],v[1],v[2]};
    const auto half = std::numbers::pi / 360;
    const auto cx = std::cos(v[0]*half), cy = std::cos(v[1]*half), cz = std::cos(v[2]*half);
    const auto sx = std::sin(v[0]*half), sy = std::sin(v[1]*half), sz = std::sin(v[2]*half);
    return {sx*cy*cz-cx*sy*sz, cx*sy*cz+sx*cy*sz, cx*cy*sz-sx*sy*cz, cx*cy*cz+sx*sy*sz};
}

void tooltip(const std::string& text)
{
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", text.c_str());
}

Json select_action(const std::string& id)
{
    return {{"op","select"},{"entity",id}};
}

std::string prefab_field(const Json& key)
{
    if (key == "name") return "이름";
    if (key == "translation") return "위치";
    if (key == "rotation") return "회전";
    if (key == "scale") return "크기";
    if (key == "color") return "색상";
    return key.get<std::string>();
}

std::string prefab_value(const Json& value, const std::string& field)
{
    if (value.is_null()) return "기본 이름";
    if (value.is_string()) return value.get<std::string>();
    const auto numbers = to_display(value,field == "rotation");
    std::string text;
    for (std::size_t i = 0; i < (field == "color" ? 4u : 3u); ++i) {
        if (i) text += ", ";
        text += std::format("{:.4g}",numbers[i]);
    }
    if (field == "rotation") text += "°";
    return text;
}

std::string lower(std::string str)
{
    for (auto& c : str) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return str;
}

}

void Editor::scene()
{
    const auto s = theme_.scale;
    const auto region = ImGui::GetContentRegionAvail();
    if (region.x < 8 || region.y < 8) return;
    ImGui::SetCursorPos(ImGui::GetCursorPos() + ImVec2(9*s,7*s));
    if (play_.active()) {
        const auto mode = runtime_.at("mode").get<std::string>();
        badge(mode == "paused" ? "PAUSED" : mode == "playing" ? "PLAY" : "...", mode == "paused" ? amber : accent);
        ImGui::SameLine();
        if (native_game()) tint(ink, "Tick " + runtime_.at("tick").dump());
        else tint(ink, std::format("Tick {}    HP {}    Enemy {}",
            runtime_.at("tick").get<std::uint64_t>(),runtime_.at("player_hp").get<int>(),runtime_.at("enemy_hp").get<int>()));
        if (region.x > 540*s) {
            ImGui::SameLine();
            tint(muted, "   /   클릭으로 조작  ·  Esc 정지");
        }
        if (!native_game()) {
            if (region.x > 420*s) ImGui::SameLine();
            button("quick_save","게임 저장",Glyph::save,can_configure(),{{"op","quick_save"}},false,0,"현재 진행 상태를 저장합니다");
            ImGui::SameLine(0,4*s);
            button("quick_load","불러오기",Glyph::folder,can_configure(),{{"op","quick_load"}},false,0,"저장한 상태로 돌아갑니다");
        }
        const auto p = ImGui::GetCursorScreenPos() + ImVec2(0,4*s);
        const auto size = ImGui::GetContentRegionAvail() - ImVec2(0,4*s);
        if (size.x > 20 && size.y > 20) {
            game_ = {int(p.x),int(p.y),int(size.x),int(size.y)};
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(p, p + size, inset);
            draw->AddText(p + ImVec2(14*s,14*s), muted, "DirectX 12 Player 연결 중");
            ImGui::Dummy(size);
            record("game","게임 화면",true,{},mode,"viewport");
        }
        return;
    }
    const auto is_play_job = job_.value("op", "") == "play";
    if (is_play_job && (job_.at("status") == "running" || job_.at("status") == "cancelling")) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started_).count();
        const auto message = std::format("{}  ·  {}초", job_.at("detail").get<std::string>(), elapsed);
        tint(amber, message);
        record("play.preparing", message.c_str(), false, {}, {}, "status");
        if (job_.at("status") == "cancelling") tint(muted, "게임을 시작하지 않고 편집 중인 장면을 유지합니다.");
        else if (dirty_) tint(muted, "변경을 검증하고 저장하면 이 장면에서 게임이 시작됩니다.");
        else tint(muted, "빌드가 끝나면 이 장면에서 게임이 시작됩니다.");
        ImGui::Separator();
    } else if ((is_play_job && job_.at("status") == "failed") || runtime_.at("mode") == "error") {
        const auto detail = runtime_.at("mode") == "error" ? runtime_.value("error", "") : job_.value("detail", "");
        tint(red, "플레이를 시작하지 못했습니다.");
        ImGui::TextWrapped("%s", detail.c_str());
        record("play.error", "플레이를 시작하지 못했습니다.", false, {}, detail, "status");
        ImGui::Separator();
    }
    const bool compact = region.x < 735*s;
    auto tool = [&](const char* id, const char* label, Glyph glyph, const char* tip) {
        button(id, compact ? "" : label,glyph,can_edit(),{{"op","tool"},{"tool",id}},tool_ == id,0,tip);
        ImGui::SameLine(0,4*s);
    };
    tool("select","선택",Glyph::select,"선택  Q");
    tool("move","이동",Glyph::move,"이동  W");
    tool("rotate","회전",Glyph::rotate,"회전  E");
    tool("scale","크기",Glyph::scale,"크기  R");
    if (available() > 155*s) {
        button("grid","",Glyph::grid,true,{{"op","grid"},{"enabled",!viewport_.grid}},viewport_.grid,0,"격자 표시");
        ImGui::SameLine(0,4*s);
        button("snap","",Glyph::magnet,true,{{"op","snap"},{"enabled",!viewport_.snap}},viewport_.snap,0,"스냅");
        ImGui::SameLine(0,4*s);
        button("focus","",Glyph::target,selection()!=nullptr,{{"op","focus"},{"entity",selected()}},false,0,"선택한 객체 보기  F");
        ImGui::SameLine(0,4*s);
        button("reset_view","",Glyph::camera,true,{{"op","reset_view"}},false,0,"기본 카메라");
        if (available() > 126*s) {
            ImGui::SameLine(region.x - 111*s);
            button("scene.add","큐브 추가",Glyph::plus,can_edit(),{{"op","scene"},{"field","create"},{"value",{0,0,.5}}},false,102);
        }
    } else ImGui::NewLine();
    auto size = ImGui::GetContentRegionAvail();
    if (size.x < 8 || size.y < 8) return;
    auto p = ImGui::GetCursorScreenPos();
    const auto result = viewport_.draw(compositor_.texture(),size,selected(),tool_,can_edit() && !popup());
    if (can_edit() && ImGui::BeginDragDropTarget()) {
        if (const auto* drop = ImGui::AcceptDragDropPayload(AssetUi::drag_type, ImGuiDragDropFlags_AcceptBeforeDelivery)) {
            const auto pos = viewport_.ground_position(ImGui::GetMousePos());
            if (!pos) ImGui::SetTooltip("바닥이 보이는 위치로 옮겨 주세요.");
            if (pos && drop->IsDelivery() && drop->DataSize == 37) {
                const std::string uuid(static_cast<const char*>(drop->Data), 36);
                submit({{"op","scene"},{"field","create_asset"},{"value",{{"asset_id",uuid},{"translation",*pos}}}});
            }
        }
        ImGui::EndDragDropTarget();
    }
    // A queued Play action can change the session after ImGui has already requested this frame's edit image.
    edit_view_visible_ = true;
    record("scene.viewport","장면 뷰포트",true,{},tool_,"viewport");
    if (result.selection) {
        submit({{"op","select"},{"entity",result.selection->empty() ? Json(nullptr) : Json(*result.selection)}});
    }
    if (!result.field.empty()) submit({{"op","scene"},{"field",result.field},{"entity",result.entity},{"value",result.value}});
    auto* draw = ImGui::GetWindowDrawList();
    // Keep the captured mouse in the viewport for continuous turning at screen edges.
    auto& io = ImGui::GetIO();
    const auto cursor = io.MousePos - p;
    if (result.flight_speed > 0 && size.x > 32 && size.y > 32 &&
        GetCapture() == window_ && GetForegroundWindow() == window_ &&
        (cursor.x < 8 || cursor.y < 8 || cursor.x >= size.x - 8 || cursor.y >= size.y - 8)) {
        const auto center = p + size * 0.5f;
        POINT point{LONG(center.x), LONG(center.y)};
        if (ClientToScreen(static_cast<HWND>(window_), &point) && SetCursorPos(point.x, point.y))
            io.MousePos = ImVec2(std::floor(center.x), std::floor(center.y));
    }
    if (size.y > 180*s && size.x > 350*s) {
        auto hint = result.flight_speed > 0
            ? std::format("WASD 이동   Q/E 하강·상승   Shift 가속   휠 속도   {:.2f} m/s", result.flight_speed)
            : std::string("우클릭 + WASD 이동   ·   Alt + 좌클릭 회전   ·   휠 확대");
        if (ImGui::CalcTextSize(hint.c_str()).x + 48*s > size.x)
            hint = result.flight_speed > 0 ? std::format("WASD 이동   Q/E 상하   {:.2f} m/s", result.flight_speed)
                                           : "우클릭 + WASD 이동   ·   Alt + 좌클릭 회전";
        const auto pos = p + ImVec2(13*s, size.y - 37*s);
        const auto extent = ImGui::CalcTextSize(hint.c_str()) + ImVec2(22*s,11*s);
        draw->AddRectFilled(pos,pos + extent,IM_COL32(15,21,30,189),5*s);
        draw->AddText(pos + ImVec2(11*s,5*s), IM_COL32(223,231,241,250),hint.c_str());
    }
}

void Editor::hierarchy()
{
    const auto s = theme_.scale;
    const auto& entities = draft().scene.at("entities");
    ImGui::SetNextItemWidth(std::max(40.f, available() - 42*s));
    ImGui::InputTextWithHint("##search","오브젝트 검색",&filter_);
    record("hierarchy.filter","오브젝트 검색",true,{},filter_,"search");
    ImGui::SameLine();
    button("hierarchy.add","",Glyph::plus,can_edit(),{{"op","scene"},{"field","create"},{"value",{0,0,.5}}},false,32,"큐브 추가");
    gap(1);
    std::map<std::string,std::vector<const Json*>> children;
    std::set<std::string> open;
    const auto filter = lower(filter_);
    for (const auto& entity : entities) {
        const auto& parent = entity.at("parent");
        children[parent.is_null() ? "" : parent.get<std::string>()].push_back(&entity);
    }
    if (reveal_) {
        auto item = selection();
        while (item && !item->at("parent").is_null()) {
            const auto parent = item->at("parent").get<std::string>();
            if (!open.insert(parent).second) break;
            item = find_entity(draft().scene, parent);
        }
    }
    auto target = [&](Json parent) {
        if (can_edit() && ImGui::BeginDragDropTarget()) {
            if (auto* payload = ImGui::AcceptDragDropPayload("MACH_ENTITY")) {
                const auto id = static_cast<const char*>(payload->Data);
                submit({{"op","scene"},{"field","parent"},{"entity",id},{"value",parent}});
            }
            ImGui::EndDragDropTarget();
        }
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{5*s,2*s});
    const auto project = document_.saved.at("name").get<std::string>();
    auto origin = ImGui::GetCursorScreenPos();
    if (ImGui::Selectable("##root",selected().empty(),0,{0,25*s})) submit({{"op","select"},{"entity",nullptr}});
    record("hierarchy.root",project,true,{{"op","select"},{"entity",nullptr}},{},"tree");
    target(nullptr);
    icon(Glyph::folder,origin + ImVec2(10*s,12*s),amber,16*s);
    ImGui::GetWindowDrawList()->AddText(origin + ImVec2(26*s,4*s),ink,project.c_str());
    auto render = [&](auto&& self, const Json& entity, int depth) -> void {
        const auto uid = id_of(entity);
        const std::string id(uid);
        const auto& c = entity.at("components");
        const auto name = entity_name(entity);
        const auto has_children = children.contains(id) && filter.empty() && depth < 64;
        const auto flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow |
            ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_OpenOnDoubleClick |
            (has_children ? 0 : ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen) |
            (selected() == id ? ImGuiTreeNodeFlags_Selected : 0) |
            (c.contains("character_motor") ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        if (open.contains(id)) ImGui::SetNextItemOpen(true);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{2*s,4*s});
        auto pos = ImGui::GetCursorScreenPos();
        const auto expanded = ImGui::TreeNodeEx(uid,flags," ");
        const auto toggled = ImGui::IsItemToggledOpen();
        const auto row = ImGui::GetItemRectSize();
        const auto clicked = ImGui::IsItemClicked();
        record("hierarchy." + id,name,true,select_action(id),{{"expanded",expanded && has_children},
            {"selected",selected()==id},{"depth",depth}},"treeitem");
        if (clicked && (!toggled || ImGui::IsMouseDoubleClicked(0))) {
            if (ImGui::IsMouseDoubleClicked(0)) submit({{"op","focus"},{"entity",id}});
            else submit(select_action(id));
        }
        if (reveal_ && id == selected()) ImGui::SetScrollHereY(.5f);
        if (can_edit() && ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("MACH_ENTITY",uid,id.size()+1);
            ImGui::TextUnformatted(name.c_str());
            ImGui::EndDragDropSource();
        }
        target(id);
        const auto info = commands::prefab_info(draft().project.at("settings"),id);
        ImU32 tag = c.contains("character_motor") ? (draft().project.at("settings").at("arena").at("enemy") == id ? red : sky) :
            c.contains("mesh_renderer") ? sky : c.contains("collider") ? amber : muted;
        if (!info.is_null()) tag = violet;
        const auto glyph = !info.is_null() ? Glyph::diamond : c.contains("character_motor") ? Glyph::group :
            c.contains("mesh_renderer") ? Glyph::cube : c.contains("collider") ? Glyph::diamond : Glyph::move;
        icon(glyph,pos + ImVec2(29*s,row.y*.5f),tag,15*s);
        ImGui::GetWindowDrawList()->AddText(pos + ImVec2(44*s,4*s),id==selected()?aqua:ink,name.c_str());
        ImGui::PopStyleVar();
        if (expanded && has_children) {
            for (auto child : children.at(id)) self(self,*child,depth+1);
            ImGui::TreePop();
        }
    };
    if (filter.empty()) {
        for (auto item : children[""]) render(render,*item,0);
    } else {
        for (const auto& entity : entities)
            if (lower(entity_name(entity)).contains(filter) || lower(id_of(entity)).contains(filter)) render(render,entity,0);
    }
    ImGui::PopStyleVar();
    reveal_ = false;
}

void Editor::transform_row(const char* label, const char* key, const Json& source, float speed)
{
    const auto s = theme_.scale;
    auto v = drag_id_ == key ? drag_value_ : to_display(source, std::string_view(key) == "rotation");
    const auto ground = viewport_.ground_limits(selected());
    const auto field = std::string_view(key);
    const bool uniform = ground && field == "scale";
    ImGui::PushID(key);
    ImGui::AlignTextToFramePadding();
    tint(muted,label);
    ImGui::SameLine(57*s);
    const auto w = std::max(34.f, std::floor((available() - 8*s) / 3));
    constexpr ImU32 colors[]{red,accent,sky};
    const char* axes[]{"X","Y","Z"};
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine(0,4*s);
        ImGui::PushID(i);
        const auto pos = ImGui::GetCursorScreenPos();
        ImGui::SetNextItemWidth(w);
        const bool locked = ground && ((field == "translation" && i == 2) || (field == "rotation" && i != 2));
        const float low = uniform ? static_cast<float>(ground->min_scale) : field == "scale" ? .001f : -100000.f;
        const float high = uniform ? static_cast<float>(ground->max_scale) : 100000.f;
        ImGui::BeginDisabled(locked);
        const bool changed = ImGui::DragFloat("##value",&v[i],speed,low,high,"%.2f",ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
        if (changed && uniform) v[0] = v[1] = v[2] = v[i];
        const auto active = ImGui::IsItemActive();
        const auto finished = ImGui::IsItemDeactivated();
        if (ImGui::IsItemActivated()) {
            drag_id_ = key;
            invalid_preview_ = false;
            drag_value_ = v;
        }
        if (active) modifying_ = true;
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(pos + ImVec2(0,5*s),pos + ImVec2(2.5f*s,ImGui::GetFrameHeight()-5*s),colors[i],1*s);
        if (w > 72*s && !active) dl->AddText(pos + ImVec2(6*s,5*s),colors[i],axes[i]);
        record(std::string("transform.") + key + "." + axes[i],std::string(label) + " " + axes[i],
            can_edit() && !locked,{},v[i],"number");
        tooltip(uniform ? "한 축을 수정하면 모든 축이 함께 바뀝니다." :
            std::string(axes[i]) + "축  ·  드래그 또는 Ctrl+클릭으로 직접 입력");
        if (changed) {
            drag_value_ = v;
            try {
                viewport_.preview(selected(),key,to_source(v,key));
                invalid_preview_ = false;
            } catch (const std::exception&) { invalid_preview_ = true; }
        }
        if (finished && drag_id_ == key) {
            if (ImGui::IsItemDeactivatedAfterEdit() && !ImGui::IsKeyPressed(ImGuiKey_Escape)) submit_edit(key,to_source(v,key));
            else viewport_.cancel_preview();
            drag_id_.clear();
            invalid_preview_ = false;
        }
        ImGui::PopID();
    }
    ImGui::PopID();
}

void Editor::color_row(const Json& source)
{
    auto value = drag_id_ == "color" ? drag_value_ : to_display(source,false);
    ImGui::SetNextItemWidth(-1);
    const auto edited = ImGui::ColorEdit4("##color",value.data(),
        ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_DisplayRGB);
    record("mesh.color","색상",can_edit(),{},value,"color");
    if (edited) {
        drag_id_ = "color";
        drag_value_ = value;
        try { viewport_.preview(selected(),"color",value); }
        catch (const std::exception& e) { fail(e); }
    }
    if (drag_id_ == "color") {
        modifying_ = true;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            viewport_.cancel_preview();
            drag_id_.clear();
        } else if (!ImGui::IsItemActive() && !ImGui::IsMouseDown(0) && !popup()) {
            submit_edit("color",drag_value_);
            drag_id_.clear();
        }
    }
}

void Editor::inspector()
{
    const auto* e = selection();
    const auto s = theme_.scale;
    if (!e) {
        tint(muted,"선택한 오브젝트가 없습니다.");
        ImGui::TextWrapped("장면에서 오브젝트를 클릭하거나 계층 구조에서 선택하세요.");
        button("inspector.add","큐브 추가",Glyph::plus,can_edit(),{{"op","scene"},{"field","create"},{"value",{0,0,.5}}});
        return;
    }
    const auto& components = e->at("components");
    const auto& transform = components.at("transform");
    if (editing_id_ != selected()) {
        name_edit_ = entity_name(*e);
        editing_id_ = selected();
    }
    auto pos = ImGui::GetCursorScreenPos();
    icon(Glyph::cube,pos + ImVec2(11*s,14*s),accent,20*s);
    ImGui::Dummy({23*s,28*s});
    ImGui::SameLine();
    ImGui::BeginDisabled(!can_edit());
    ImGui::SetNextItemWidth(std::max(50.f,available() - 41*s));
    ImGui::PushFont(theme_.bold,17);
    const auto enter = ImGui::InputText("##entity-name",&name_edit_,ImGuiInputTextFlags_EnterReturnsTrue);
    const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
    record("entity.name","이름",can_edit(),{},name_edit_,"text");
    if (ImGui::IsItemActive()) modifying_ = true;
    if ((enter || deactivated) && name_edit_ != entity_name(*e)) submit_edit("name",name_edit_);
    ImGui::PopFont();
    ImGui::EndDisabled();
    ImGui::SameLine();
    button("entity.focus","",Glyph::target,true,{{"op","focus"},{"entity",selected()}},false,32,"선택한 객체 보기  F");
    tint(muted,"ID   " + short_id(selected()));
    tooltip(selected() + "  ·  클릭하여 복사");
    if (ImGui::IsItemClicked()) ImGui::SetClipboardText(selected().c_str());
    const auto info = commands::prefab_info(draft().project.at("settings"),selected());
    if (!info.is_null()) {
        ImGui::SameLine();
        badge(info.at("role") == "source" ? "프리팹 원본" : "인스턴스",violet);
    }
    if (play_.active() && (runtime_.at("player_id") == selected() || runtime_.at("enemy_id") == selected())) {
        const bool player = runtime_.at("player_id") == selected();
        const auto& point = runtime_.at(player ? "player_position" : "enemy_position");
        if (point.is_array() && point.size() == 3) tint(amber,
            std::format("PLAY{}   ·   ({:.2f}, {:.2f}, {:.2f})",native_game() ? "" : "   HP " + runtime_.at(player ? "player_hp" : "enemy_hp").dump(),
                point[0].get<double>(),point[1].get<double>(),point[2].get<double>()));
    }
    ImGui::BeginDisabled(!can_edit());
    ImGui::SeparatorText("Transform");
    transform_row("위치","translation",transform.at("translation"),.025f);
    transform_row("회전","rotation",transform.at("rotation"),.5f);
    transform_row("크기","scale",transform.at("scale"),.01f);
    if (invalid_preview_) tint(red,"변환값을 확인하세요.");
    ImGui::AlignTextToFramePadding();
    tint(muted,"부모");
    ImGui::SameLine(57*s);
    const auto parent = e->value("parent",Json(nullptr));
    ImGui::SetNextItemWidth(-1);
    const auto ancestor = parent.is_null() ? nullptr : find_entity(draft().scene,parent.get<std::string>());
    const auto expanded = ImGui::BeginCombo("##parent",ancestor ? entity_name(*ancestor).c_str() : "장면 루트");
    record("entity.parent","부모",can_edit(),{},parent,"choice");
    if (expanded) {
        if (ImGui::Selectable("장면 루트",!ancestor)) submit_edit("parent",nullptr);
        for (const auto& item : draft().scene.at("entities")) {
            const auto id = id_of(item);
            if (selected() == id) continue;
            ImGui::PushID(id);
            if (ImGui::Selectable(entity_name(item).c_str(),parent == id)) submit_edit("parent",id);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (components.contains("mesh_renderer")) {
        const auto& mesh = components.at("mesh_renderer");
        ImGui::SeparatorText("Mesh Renderer");
        const auto& asset = mesh.at("asset_id").get_ref<const std::string&>();
        if (native_game() && !asset.starts_with("builtin.")) {
            const auto& models = document_.saved.at("assets");
            auto caption = short_id(asset);
            for (const auto& row : models)
                if (row.at("asset_id") == asset) caption = document_.asset_name(row);
            ImGui::SetNextItemWidth(-1);
            const auto open = ImGui::BeginCombo("##entity-mesh",caption.c_str());
            record("entity.mesh","모델 교체",can_edit(),{},asset,"choice");
            if (open) {
                for (const auto& row : models) {
                    const auto& id = row.at("asset_id").get_ref<const std::string&>();
                    ImGui::PushID(id.c_str());
                    const auto label = document_.asset_name(row) + "   ·   " + short_id(id);
                    if (ImGui::Selectable(label.c_str(),id == asset,
                            row.value("stale",false) ? ImGuiSelectableFlags_Disabled : 0) && id != asset)
                        submit_edit("asset_id",id);
                    tooltip(row.at("source").get<std::string>());
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        } else {
            tint(muted,asset.starts_with("builtin.") ? asset : "Mesh   " + short_id(asset));
            tooltip(asset);
        }
        color_row(mesh.at("color"));
        const auto& settings = draft().project.at("settings");
        if (components.contains("character_motor") && info.is_null() && settings.contains("character_presentation") &&
            settings.contains("arena") && settings.at("arena").at("enemy") != selected()) {
            ImGui::SeparatorText("플레이어 장비");
            const auto& models = document_.saved.at("assets");
            const auto slots = settings.at("character_presentation").value("loadout",Json::object());
            std::string held;
            if (slots.contains("weapon") && slots.at("weapon").is_string()) {
                if (const auto* child = find_entity(draft().scene,slots.at("weapon").get<std::string>()))
                    held = child->at("components").at("mesh_renderer").at("asset_id").get<std::string>();
            }
            auto choose = [&](const char* slot, const char* label, const std::string& current) {
                ImGui::PushID(slot);
                ImGui::AlignTextToFramePadding();
                tint(muted,label);
                ImGui::SameLine(76*s);
                ImGui::SetNextItemWidth(-1);
                std::string caption = current.empty() ? "미장착" : short_id(current);
                for (const auto& row : models)
                    if (row.at("asset_id") == current) caption = document_.asset_name(row) + "   ·   " + short_id(current);
                const bool open = ImGui::BeginCombo("##model",caption.c_str());
                record(std::string("loadout.") + slot,label,can_edit(),{},current,"choice");
                if (open) {
                    for (const auto& row : models) {
                        const auto& id = row.at("asset_id").get_ref<const std::string&>();
                        ImGui::PushID(id.c_str());
                        const auto option = document_.asset_name(row) + "   ·   " + short_id(id);
                        if (ImGui::Selectable(option.c_str(),current == id,
                                              row.value("stale",false) ? ImGuiSelectableFlags_Disabled : 0) && current != id) {
                            Json value{{"model",nullptr},{"weapon",nullptr}};
                            value[slot] = id;
                            submit_edit("loadout",value);
                        }
                        tooltip(row.at("source").get<std::string>());
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            };
            choose("model","캐릭터",asset);
            choose("weapon","오른손",held);
        }
    }
    if (components.contains("collider")) {
        const auto& c = components.at("collider");
        ImGui::SeparatorText("Collider");
        tint(muted,c.at("shape").get<std::string>() + "   /   " + c.at("layer").get<std::string>() +
            (c.at("is_trigger") == true ? "   /   Trigger" : ""));
        tooltip(c.dump(2));
    }
    const auto& actors = draft().project.at("settings").at("combat").at("actors");
    if (const auto* game = native_game()) {
        for (const auto& [role, binding] : game->at("roles").items()) {
            if (binding.at("entity") != selected()) continue;
            ImGui::SeparatorText("게임 모듈");
            tint(aqua, role);
            ImGui::SameLine();
            tint(muted, binding.at("required") == true ? "필수 오브젝트" : "장면 오브젝트");
            if (const auto limits = viewport_.ground_limits(selected()))
                ImGui::TextWrapped("지면 배치  ·  Z축 회전  ·  균일 크기 %.3g ~ %.3g",limits->min_scale,limits->max_scale);
            if (components.contains("mesh_renderer")) {
                for (const auto& row : document_.saved.at("assets")) {
                    if (row.at("asset_id") == components.at("mesh_renderer").at("asset_id") &&
                        row.at("key") != binding.at("original_key"))
                        ImGui::TextWrapped("교체한 모델은 관절 동작을 공유하지 않습니다. 원본으로 되돌리면 동작도 복원됩니다.");
                }
            }
        }
    } else for (const auto& actor : actors) if (actor.at("id") == selected()) {
        ImGui::SeparatorText("Combat");
        ImGui::AlignTextToFramePadding();
        tint(muted,"초기 HP   " + actor.at("health").dump());
        ImGui::SameLine(122*s);
        ImGui::AlignTextToFramePadding();
        parameter_row("damage", parameters_.at("damage"), false, true);
    }
    ImGui::SeparatorText("Prefab");
    const auto prefab = [&](const char* action, const char* label, bool enabled = true) {
        button(action,label,Glyph::diamond,can_edit() && enabled,{{"op","prefab"},{"action",action},{"entity",selected()}});
    };
    if (info.is_null()) {
        prefab("create","프리팹으로 만들기",!components.contains("character_motor"));
    } else if (info.at("role") == "source") {
        if (info.at("root") == selected()) {
            prefab("instantiate","인스턴스 생성");
            ImGui::SameLine();
            prefab("reapply","재적용");
            if (info.at("instances").empty()) prefab("detach","프리팹 해제");
        } else button("source","원본 루트",Glyph::diamond,can_edit(),select_action(info.at("root").get<std::string>()));
        tint(violet,std::format("원본 r{}   ·   인스턴스 {}개",info.at("revision").dump(),info.at("instances").size()));
        if (!info.at("linked_overrides").empty()) tint(muted,"개별 수정한 인스턴스");
        for (const auto& linked : info.at("linked_overrides")) {
            const auto id = linked.at("entity").get<std::string>();
            std::string summary;
            for (const auto& key : linked.at("fields")) {
                if (!summary.empty()) summary += ", ";
                summary += prefab_field(key);
            }
            button(("prefab.instance." + id).c_str(),short_id(id).c_str(),Glyph::arrow,can_edit(),select_action(id));
            tooltip("인스턴스 선택   " + id);
            ImGui::SameLine();
            ImGui::PushTextWrapPos();
            tint(violet,summary);
            ImGui::PopTextWrapPos();
        }
    } else {
        button("source","원본 선택",Glyph::diamond,can_edit(),select_action(info.at("source").get<std::string>()));
        ImGui::SameLine();
        prefab("revert","전체 되돌리기",!info.at("overrides").empty());
        tooltip("선택한 객체에서 수정한 항목을 모두 원본 값으로 되돌립니다.");
        if (info.at("root") == selected()) prefab("detach","연결 해제");
        else button("prefab.root","인스턴스 루트",Glyph::group,can_edit(),select_action(info.at("root").get<std::string>()));
        for (const auto& detail : info.at("override_details")) {
            const auto field = detail.at("field").get<std::string>();
            const auto label = prefab_field(detail.at("field"));
            ImGui::Separator();
            tint(violet,std::format("{}   ·   기준 r{}",label,detail.at("base_revision").dump()));
            tooltip(detail.at("path").get<std::string>() + "\n" + detail.at("inherited").dump() + " → " + detail.at("value").dump());
            ImGui::PushTextWrapPos();
            tint(muted,"기본   " + prefab_value(detail.at("inherited"),field));
            tint(ink,"수정   " + prefab_value(detail.at("value"),field));
            ImGui::PopTextWrapPos();
            button(("prefab.revert." + field).c_str(),"되돌리기",Glyph::undo,can_edit(),
                {{"op","prefab"},{"action","revert"},{"entity",selected()},{"value",field}},false,0,
                (label + "만 원본 값으로 되돌립니다.").c_str());
            ImGui::SameLine();
            button(("prefab.apply." + field).c_str(),"원본에 적용",Glyph::diamond,can_edit(),
                {{"op","prefab"},{"action","apply_override"},{"entity",selected()},{"value",field}},false,0,
                (label + " 값을 원본에 적용합니다. 다른 인스턴스의 개별 수정과 배치 간격은 유지됩니다.").c_str());
        }
    }
    gap(1);
    button("entity.duplicate","메시 복제",Glyph::cube,can_edit() && components.contains("mesh_renderer"),
           {{"op","scene"},{"field","duplicate"},{"entity",selected()}},false,0,"시각 메시만 복제  Ctrl+D");
    ImGui::SameLine();
    button("entity.delete","삭제",Glyph::cross,can_edit(),
           {{"op","scene"},{"field","delete"},{"entity",selected()},{"value",true}},false,0,"삭제  Del");
    ImGui::EndDisabled();
}

void Editor::asset_options(const Json& asset)
{
    const auto s = theme_.scale;
    const bool editable = can_edit() && !dirty_;
    const auto& id = asset.at("asset_id");
    const auto width = available() / s;
    strong(theme_,"가져오기 설정");
    if (width > 460) {
        ImGui::SameLine();
        tint(muted,"   " + short_id(id.get<std::string>()) + "   /   프로젝트 폴더 기준 경로");
        tooltip(id.get<std::string>());
    }
    ImGui::Separator();
    const int columns = width >= 840 ? 4 : width >= 490 ? 2 : 1;
    const auto table = ImGui::BeginTable("asset-options",columns,ImGuiTableFlags_SizingStretchProp);
    if (table && columns == 4) {
        ImGui::TableSetupColumn("source",ImGuiTableColumnFlags_WidthStretch,1.5f);
        ImGui::TableSetupColumn("variants",ImGuiTableColumnFlags_WidthStretch,1.5f);
        ImGui::TableSetupColumn("style",ImGuiTableColumnFlags_WidthFixed,105*s);
        ImGui::TableSetupColumn("target",ImGuiTableColumnFlags_WidthFixed,230*s);
    }
    ImGui::BeginDisabled(!editable);
    auto input = [&](const char* key, const char* caption, const char* hint) {
        if (table) ImGui::TableNextColumn();
        ImGui::PushID(key);
        auto& text = asset_options_.at(key).get_ref<std::string&>();
        ImGui::TextUnformatted(caption);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::InputTextWithHint("##path",hint,&text)) touch();
        record(std::string("asset.")+key,caption,editable,{},text,"text");
        ImGui::PopID();
    };
    input("source","원본 파일","예) Assets/character.glb");
    input("variants","재질 설정 파일","비워 두면 연결 해제");
    auto choice = [&](const char* key, const char* caption, std::initializer_list<const char*> options) {
        if (table) ImGui::TableNextColumn();
        ImGui::PushID(key);
        auto& text = asset_options_.at(key).get_ref<std::string&>();
        ImGui::TextUnformatted(caption);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##option",text.c_str())) {
            for (const auto* value : options) {
                if (ImGui::Selectable(value,text == value)) {
                    text = value;
                    touch();
                }
            }
            ImGui::EndCombo();
        }
        record(std::string("asset.")+key,caption,editable,{},text,"combo");
        ImGui::PopID();
    };
    choice("style","재질 형식",{"toon","pbr"});
    choice("target","가져오기 대상",{"windows-x64","windows-x64-development","windows-x64-shipping"});
    ImGui::EndDisabled();
    if (table) ImGui::EndTable();
    ImGui::Spacing();
    Json command{{"op","asset_reimport"},{"asset_id",id},{"expected_key",asset.at("key")}};
    for (const auto* key : {"source","variants","style","target"}) {
        const auto& value = asset_options_.at(key);
        if (value != asset.at(key)) command[key] = value == "" ? Json(nullptr) : value;
    }
    if (command.contains("variants") && command.at("variants").is_null()) tint(amber,"재질 설정 파일과의 연결이 해제됩니다.");
    button("asset.apply","적용 및 재가져오기",Glyph::reload,editable && asset_options_.at("source") != "",command,true);
    if (available() > 202*s) ImGui::SameLine();
    button("asset.close","닫기",Glyph::none,!busy(),{{"op","asset_settings"},{"asset_id",id},{"visible",false}});
    if (dirty_) tint(amber,"프로젝트 변경을 저장한 뒤 에셋을 다시 가져올 수 있습니다.");
    if (job_.value("op","") == "asset_reimport" && job_.at("status") == "failed")
        ImGui::TextWrapped("%s   %s",job_.at("code").get_ref<const std::string&>().c_str(),
            job_.at("detail").get_ref<const std::string&>().c_str());
}

void Editor::assets()
{
    const auto s = theme_.scale;
    const auto& assets = document_.saved.at("assets");
    if (!asset_options_.is_null()) {
        for (const auto& item : assets) {
            if (item.at("asset_id") == asset_options_.at("asset_id")) {
                asset_options(item);
                return;
            }
        }
        asset_options_ = nullptr;
    }
    ImGui::AlignTextToFramePadding();
    strong(theme_, "Project");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    tint(muted, " /   " + document_.saved.at("name").get<std::string>() + "   /   Assets");
    if (available() > 310*s) {
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 100*s);
        button("assets.refresh","새로고침",Glyph::reload,can_edit() && !dirty_,{{"op","refresh"}},false,100);
    }
    ImGui::Separator();
    const auto right = std::clamp(available()*.38f,230*s,410*s);
    const bool split = available() > 550*s;
    if (split) ImGui::BeginChild("files",{available()-right,0});
    const auto tile = [&](const std::string& id, const std::string& name, const char* type, Glyph icon_type, ImU32 fg,
                          bool chosen, Json command) {
        const auto pos = ImGui::GetCursorScreenPos();
        ImGui::PushID(id.c_str());
        const auto wide = std::min(128*s,std::max(80*s,available()));
        auto pressed = ImGui::Selectable("##asset",chosen,ImGuiSelectableFlags_AllowDoubleClick,{wide,106*s});
        const auto twice = ImGui::IsMouseDoubleClicked(0);
        record("asset." + id,name,true,command,chosen,"asset");
        tooltip(name);
        auto* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(pos + ImVec2(3*s,1*s),pos + ImVec2(wide-3*s,63*s),inset,6*s);
        icon(icon_type,pos + ImVec2(wide*.5f,32*s),fg,34*s);
        const auto label = ImGui::CalcTextSize(name.c_str());
        dl->PushClipRect(pos,pos+ImVec2(wide,108*s),true);
        dl->AddText(pos + ImVec2(std::max(4*s,(wide-label.x)*.5f),66*s),ink,name.c_str());
        dl->AddText(pos + ImVec2((wide-ImGui::CalcTextSize(type).x)*.5f,85*s),fg,type);
        dl->PopClipRect();
        if (pressed) {
            asset_id_ = id;
            if (command.is_object() && (twice || icon_type == Glyph::diamond)) submit(command);
            touch();
        }
        ImGui::PopID();
        if (ImGui::GetWindowContentRegionMax().x - (pos.x-ImGui::GetWindowPos().x) > 258*s)
            ImGui::SameLine(0,9*s);
    };
    if (asset_id_.empty()) asset_id_ = assets.empty() ? "scene" : assets.front().at("asset_id").get<std::string>();
    tile("scene","Arena","SCENE",Glyph::group,accent,asset_id_ == "scene",{{"op","reset_view"}});
    tile("cube","Cube","BUILT-IN",Glyph::cube,sky,asset_id_ == "cube",{{"op","scene"},{"field","create"},{"value",{0,0,.5}}});
    const Json* asset = nullptr;
    for (const auto& a : assets) {
        const auto id = a.at("asset_id").get<std::string>();
        if (asset_id_ == id) asset = &a;
        tile(id, document_.asset_name(a),a.value("stale",false) ? "CHANGED" : "MESH",
            Glyph::cube,a.value("stale",false) ? amber : sky,asset_id_ == id,{});
    }
    for (const auto& entity : draft().scene.at("entities")) {
        const std::string id = id_of(entity);
        const auto info = commands::prefab_info(draft().project.at("settings"),id);
        if (!info.is_null() && info.at("role") == "source" && info.at("root") == id)
            tile(id,entity_name(entity),"PREFAB",Glyph::diamond,violet,asset_id_ == id, select_action(id));
    }
    ImGui::NewLine();
    if (split) {
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("details",{0,0},ImGuiChildFlags_Borders);
    }
    if (asset) {
        const auto id = asset->at("asset_id").get<std::string>();
        const auto key = asset->at("key").get<std::string>();
        const auto name = document_.asset_name(*asset);
        strong(theme_, name.c_str());
        tooltip(asset->at("source").get<std::string>());
        ImGui::SameLine();
        if (asset->value("stale",false)) {
            badge("변경됨", amber);
            tooltip(asset->value("reason",""));
        } else badge("준비됨", accent);
        tint(muted,"Asset ID    " + short_id(id));
        tooltip(id);
        tint(muted,"Cache       " + key.substr(0,12) + "    /    " + asset->value("style",""));
        tooltip(asset->at("source").get<std::string>());
        button("asset.reimport","다시 가져오기",Glyph::reload,can_edit() && !dirty_,
            {{"op","asset_reimport"},{"asset_id",id},{"expected_key",key}},false,0,"원본 경로에서 다시 가져오기");
        if (available() > 247*s) ImGui::SameLine();
        button("asset.reimport.options","가져오기 설정",Glyph::settings,can_edit() && !dirty_,
            {{"op","asset_settings"},{"asset_id",id},{"visible",true}},false,0,
            "이동한 원본을 연결하거나 재질과 빌드 대상을 변경합니다.");
        for (const auto& entity : draft().scene.at("entities")) {
            const auto& parts = entity.at("components");
            if (parts.contains("mesh_renderer") && parts.at("mesh_renderer").at("asset_id") == id) {
                if (available() > 355*s) ImGui::SameLine();
                const auto select = std::string("asset.reference.") + id_of(entity);
                button(select.c_str(),entity_name(entity).c_str(),Glyph::target,true,select_action(id_of(entity)));
                break;
            }
        }
    } else if (asset_id_ == "cube") {
        strong(theme_,"Cube");
        tint(muted,"기본 메시    1 × 1 × 1 m");
        button("asset.create","장면에 추가",Glyph::plus,can_edit(),{{"op","scene"},{"field","create"},{"value",{0,0,.5}}});
    } else if (auto source = find_entity(draft().scene,asset_id_)) {
        strong(theme_,entity_name(*source).c_str());
        button("asset.instance","인스턴스 생성",Glyph::plus,can_edit(),{{"op","prefab"},{"action","instantiate"},{"entity",asset_id_}});
    } else {
        strong(theme_,document_.saved.at("name").get_ref<const std::string&>().c_str());
        const auto& labels = document_.saved.at("labels");
        const auto& bindings = draft().project.at("bindings");
        for (auto slot : {"render.style","camera.primary"}) {
            const auto id = bindings.at(slot).get<std::string>();
            tint(muted, labels.at(slot).get<std::string>() + "    " + labels.value(id, id));
        }
        button("asset.modules","프로젝트 설정",Glyph::list,true,{{"op","panel"},{"panel","modules"},{"visible",true}});
    }
    if (split) ImGui::EndChild();
}

void Editor::vfx_panel()
{
    if (native_game()) {
        strong(theme_, "게임 이펙트");
        ImGui::TextWrapped("이 프로젝트는 게임 모듈에서 이펙트를 그립니다. 게임 코드 탭에서 C++ 소스 폴더를 여세요.");
        button("vfx.game","게임 코드",Glyph::file,true,{{"op","panel"},{"panel","script"},{"visible",true}});
        return;
    }
    strong(theme_, "AetherFX  ·  실시간 이펙트");
    ImGui::TextWrapped("예제나 참고 자료로 시안을 만들고 미리보기에서 확인한 버전을 등록하세요. 등록 후 목록을 새로고침하고 F5로 게임에서 확인할 수 있습니다.");
    if (vfx_process_ && WaitForSingleObject(static_cast<HANDLE>(vfx_process_), 0) != WAIT_TIMEOUT) {
        DWORD code{};
        GetExitCodeProcess(static_cast<HANDLE>(vfx_process_), &code);
        CloseHandle(static_cast<HANDLE>(vfx_process_));
        vfx_process_ = nullptr;
        vfx_status_ = code ? std::format("이펙트 작업창 종료 · 코드 {}. tools/vfx/install.ps1 설치 상태를 확인하세요.", code)
                           : "작업창을 닫았습니다. 등록한 효과는 목록 새로고침으로 확인하세요.";
    }
    if (button("vfx.open", vfx_process_ ? "작업창 실행 중" : "이펙트 작업창 열기",
               Glyph::sparkle, !vfx_process_ && can_edit(), {}, true)) {
        const auto source = fs::u8path(MAHA_SOURCE_ROOT);
        auto root = fs::path(environment(L"MAHA_AETHERFX_ROOT"));
        if (root.empty()) root = fs::path(environment(L"USERPROFILE")) / L"MachAI/AetherFX";
        const auto python = root / L".venv/Scripts/python.exe";
        const auto script = source / L"tools/vfx/studio.py";
        std::error_code ec;
        if (!root.is_absolute() || !fs::is_regular_file(python, ec) || !fs::is_regular_file(script, ec)) {
            vfx_status_ = "작업창을 찾을 수 없습니다. 저장소에서 pwsh -File tools/vfx/install.ps1 을 실행하세요.";
        } else {
            auto line = quote_argument(python.native()) + L" -E -s -X utf8 " + quote_argument(script.native()) +
                        L" --project " + quote_argument(document_.root.native());
            STARTUPINFOW startup{sizeof(startup)};
            PROCESS_INFORMATION process{};
            if (CreateProcessW(python.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                               source.c_str(), &startup, &process)) {
                CloseHandle(process.hThread);
                vfx_process_ = process.hProcess;
                vfx_status_ = "작업창에서 예제를 골라 시작하세요. Codex 생성은 계정 사용량을 소모합니다.";
            } else {
                vfx_status_ = std::format("작업창 실행 실패 · Win32 {}", GetLastError());
            }
        }
    }
    if (available() > 340) ImGui::SameLine();
    button("vfx.refresh", "목록 새로고침", Glyph::reload, can_edit() && !dirty_, {{"op", "refresh"}});
    if (dirty_) tint(amber, "변경된 장면을 저장하면 목록을 새로고침할 수 있습니다.");
    if (!vfx_status_.empty()) ImGui::TextWrapped("%s", vfx_status_.c_str());
    if (document_.saved.contains("vfx_error")) {
        const auto& error = document_.saved.at("vfx_error");
        tint(amber, "이펙트 등록 파일을 확인하세요.");
        ImGui::TextWrapped("%s", error.at("message").get_ref<const std::string&>().c_str());
        return;
    }
    const auto& bindings = document_.saved.at("vfx");
    ImGui::SeparatorText("프로젝트 이펙트");
    record("vfx.bindings", "등록된 이펙트", true, {}, bindings, "status");
    if (bindings.empty()) {
        tint(muted, "등록된 이펙트가 없습니다.");
        return;
    }
    if (ImGui::BeginTable("##fxTable", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
        for (auto title : {"이름", "발동", "위치 (m)", "크기"}) ImGui::TableSetupColumn(title);
        ImGui::TableHeadersRow();
        for (const auto& item : bindings) {
            const auto& trigger = item.at("trigger");
            const auto& offset = item.at("offset");
            const char* label = trigger == "startup" ? (item.at("loop").get<bool>() ? "시작 · 반복" : "시작") :
                trigger == "attack_started" ? "공격" : trigger == "hit" ? "명중" : "사망";
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(item.at("id").get_ref<const std::string&>().c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(item.at("enabled").get<bool>() ? label : "꺼짐");
            ImGui::TableNextColumn();
            ImGui::Text("%.2f, %.2f, %.2f", offset[0].get<double>(), offset[1].get<double>(), offset[2].get<double>());
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", item.at("scale").get<double>());
        }
        ImGui::EndTable();
    }
}

void Editor::character_panel()
{
    // Initial docking can briefly draw a tab that will actually be hidden.
    if (!ImGui::IsWindowAppearing()) asset_client_.open();
    if (ImGui::SmallButton(advanced_assets_ ? "AI 에셋 스튜디오로 돌아가기" : "기존 작업창 · 툰 조명"))
        advanced_assets_ = !advanced_assets_;
    record("character.advanced", "기존 작업창 · 툰 조명", true, {}, advanced_assets_, "toggle");
    if (!advanced_assets_) {
        asset_ui_.draw(theme_, window_, document_.root, asset_client_.snapshot(), can_edit(), asset_client_.pending(),
            [this](Json action) { submit(std::move(action)); }, compositor_.preview(), !dirty_);
        for (const auto& control : asset_ui_.controls()) controls_.push_back(control);
        return;
    }
    const auto source = fs::u8path(MAHA_SOURCE_ROOT);
    const auto job = source / "out" / "character-jobs" /
        fs::u8path(document_.saved.at("project_id").get<std::string>());
    const auto log = job / "studio.log";
    bool launch_error{};
    const bool running = character_process_ &&
        WaitForSingleObject(static_cast<HANDLE>(character_process_), 0) == WAIT_TIMEOUT;
    if (character_process_ && !running) {
        DWORD code{};
        GetExitCodeProcess(static_cast<HANDLE>(character_process_), &code);
        CloseHandle(static_cast<HANDLE>(character_process_));
        character_process_ = nullptr;
        character_status_ = std::format("3D 모델 작업창 종료 · 코드 {}", code);
    }

    strong(theme_, "3D 모델 생성");
    ImGui::TextWrapped("작업창에서 카테고리와 시도 횟수를 정하고 프롬프트나 이미지를 입력하세요. 여러 모델은 벌크 모드에서 큐에 추가할 수 있습니다.");
    tint(muted, "작업 폴더   " + utf8(job));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", utf8(job).c_str());
    if (dirty_) tint(amber, "모델 등록과 새로고침 전에 현재 장면 변경을 저장하세요.");
    if (button("character.open", running ? "3D 모델 작업창 실행 중" : "모델 생성 작업창 열기",
        Glyph::sparkle, !running && !closing_ && !dirty_, {}, true)) {
        const auto script = source / "tools" / "character" / "studio.py";
        std::array<wchar_t, 32768> executable{};
        const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        const auto python = character_python(environment(L"MAHA_CHARACTER_PYTHON"),
            environment(L"USERPROFILE"), environment(L"PATH"));
        if (python.empty()) {
            character_status_ = "Python을 찾을 수 없습니다. MAHA_CHARACTER_PYTHON에 python.exe 절대 경로를 지정하세요.";
            launch_error = true;
        } else if (!fs::is_regular_file(script)) {
            character_status_ = "tools/character/studio.py를 찾을 수 없습니다.";
            launch_error = true;
        } else if (length == 0 || length >= static_cast<DWORD>(executable.size())) {
            character_status_ = std::format("MachStudio 실행 경로를 확인할 수 없습니다 · Win32 {}", GetLastError());
            launch_error = true;
        } else if (!fs::is_regular_file(fs::path(executable.data()).parent_path() / "assetcook.exe")) {
            character_status_ = "assetcook.exe가 없습니다. MachStudio와 assetcook을 함께 빌드하세요.";
            launch_error = true;
        } else {
            const auto assetcook = fs::path(executable.data()).parent_path() / "assetcook.exe";
            std::wstring command = quote_argument(python.native());
            const std::array<std::wstring, 7> arguments{script.native(), L"--job", job.native(),
                    std::wstring(L"--project"), document_.root.native(), std::wstring(L"--assetcook"), assetcook.native()};
            for (const auto& argument : arguments) {
                command += L" " + quote_argument(argument);
            }
            STARTUPINFOW startup{sizeof(startup)};
            PROCESS_INFORMATION process{};
            if (CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                    source.c_str(), &startup, &process)) {
                CloseHandle(process.hThread);
                character_process_ = process.hProcess;
                character_status_ = "3D 모델 작업창을 열었습니다. 다시 열면 이 프로젝트의 큐가 복원됩니다.";
            } else {
                character_status_ = std::format("python.exe 실행 실패 · Win32 {}", GetLastError());
                launch_error = true;
            }
        }
    }
    std::ifstream stream(log, std::ios::binary);
    if (stream && !launch_error) {
        stream.seekg(0, std::ios::end);
        const std::streamoff length = stream.tellg();
        if (length > 0) {
            const auto offset = std::max<std::streamoff>(0, length - 4096);
            stream.seekg(offset);
            std::string tail(static_cast<std::size_t>(length - offset), '\0');
            stream.read(tail.data(), static_cast<std::streamsize>(tail.size()));
            const auto end = tail.find_last_not_of("\r\n \t");
            if (end != std::string::npos) {
                const auto start = tail.find_last_of("\r\n", end);
                character_status_ = tail.substr(start == std::string::npos ? 0 : start + 1,
                    end - (start == std::string::npos ? 0 : start + 1) + 1);
            }
        }
    }
    if (!character_status_.empty()) {
        ImGui::TextWrapped("%s", character_status_.c_str());
        record("character.status", "3D 모델 생성 진행 상태", true, {}, character_status_, "status");
    } else {
        tint(muted, "아직 생성 작업이 없습니다.");
    }

    ImGui::SeparatorText("등록 에셋 배치");
    ImGui::TextWrapped("완성된 모델은 이 프로젝트에 자동 등록됩니다. 등록 에셋을 새로고침한 뒤 모델과 위치를 선택하고 장면에 배치하세요.");
    button("character.refresh", "등록 에셋 새로고침", Glyph::reload, can_edit() && !dirty_,
        {{"op","refresh"}});
    const auto& assets = document_.saved.at("assets");
    if (assets.empty()) {
        tint(muted, "아직 등록된 모델이 없습니다.");
    } else {
        if (!std::ranges::any_of(assets, [&](const Json& asset) { return asset.at("asset_id") == character_asset_id_; }))
            character_asset_id_ = assets.front().at("asset_id").get<std::string>();
        const auto selected_asset = std::ranges::find_if(assets, [&](const Json& asset) {
            return asset.at("asset_id") == character_asset_id_;
        });
        const bool asset_ready = selected_asset != assets.end() && !selected_asset->value("stale", false);
        const auto preview = (selected_asset == assets.end() ? "" : document_.asset_name(*selected_asset) + "   ·   ") +
            short_id(character_asset_id_);
        if (ImGui::BeginCombo("##character.asset", preview.c_str())) {
            for (const auto& asset : assets) {
                const auto id = asset.at("asset_id").get<std::string>();
                const auto filename = document_.asset_name(asset);
                const auto label = filename + "   ·   " + short_id(id);
                ImGui::BeginDisabled(asset.value("stale", false));
                if (ImGui::Selectable(label.c_str(), id == character_asset_id_)) character_asset_id_ = id;
                ImGui::EndDisabled();
            }
            ImGui::EndCombo();
        }
        record("character.asset", "배치할 모델 에셋", true, {}, character_asset_id_, "combo");
        ImGui::SetNextItemWidth(-1);
        ImGui::DragFloat3("##character.position", character_position_, .05f, -10000, 10000, "%.2f m");
        const Json position{character_position_[0], character_position_[1], character_position_[2]};
        record("character.position", "장면 배치 위치", true,
            {{"op","scene"},{"field","create_asset"},
             {"value",{{"asset_id",character_asset_id_},{"translation",position}}}}, position, "vector3");
        button("character.place", "장면에 배치", Glyph::plus, can_edit() && asset_ready,
            {{"op","scene"},{"field","create_asset"},
             {"value",{{"asset_id",character_asset_id_},{"translation",position}}}});
        if (!asset_ready) tint(amber, "에셋이 변경되어 배치할 수 없습니다. 에셋 패널에서 다시 가져오세요.");
        if (!selected().empty()) {
            ImGui::SameLine();
            button("character.prefab", "선택 항목 프리팹화", Glyph::diamond,
                can_edit() && selection() && selection()->at("components").contains("mesh_renderer"),
                {{"op","prefab"},{"action","create"},{"entity",selected()}});
        }
    }

    ImGui::SeparatorText("툰 조명");
    const bool toon = draft().project.at("bindings").value("render.style", "") == "maha.render.toon";
    if (!toon) tint(amber, "프로젝트 렌더링 형식을 툰으로 바꾸면 조명 설정을 편집할 수 있습니다.");
    const auto settings = draft().project.at("settings").value("toon", Json::object());
    const bool editable = toon && can_edit();
    // ImGui releases the widget a frame after its last change. Keep the draft untouched until then.
    const auto finish_light = [&](const char* key, bool changed, std::array<float,4> values) {
        if (changed) {
            drag_id_ = key;
            drag_value_ = values;
        }
        if (drag_id_ != key) return false;
        if (!editable || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            drag_id_.clear();
            return false;
        }
        if (ImGui::IsItemActive() || ImGui::IsMouseDown(0) || popup()) {
            modifying_ = true;
            return false;
        }
        drag_id_.clear();
        return true;
    };
    const auto scalar = [&](const char* key, const char* title, float fallback, float speed, float min, float max) {
        float value = drag_id_ == key ? drag_value_[0] : settings.value(key, fallback);
        tint(muted, title);
        ImGui::BeginDisabled(!editable);
        ImGui::SetNextItemWidth(-1);
        const bool changed = ImGui::DragFloat(key, &value, speed, min, max, std::string_view(key) == "light_lux" ? "%.0f" : "%.3f");
        const bool commit = finish_light(key, changed, {value});
        record(std::string("character.toon.") + key, title, editable,
            {{"op","toon_settings"},{"field",key},{"value",value}}, value, "number");
        ImGui::EndDisabled();
        if (commit) submit({{"op","toon_settings"},{"field",key},{"value",value}});
    };
    scalar("ambient", "환경광", .40f, .005f, 0, 1);
    scalar("shadow_strength", "그림자 강도", .85f, .005f, 0, 1);
    scalar("softness", "그림자 부드러움", .045f, .001f, 0, 1);
    scalar("face_fill", "얼굴 보정광", .75f, .005f, 0, 1);
    scalar("light_lux", "광원 조도 (lux)", 1000.f, 10.f, 0, 1e9f);
    scalar("exposure_ev", "노출 (EV)", 0.f, .05f, -24, 24);
    auto outline = settings.value("outline_color", Json{0.02, 0.02, 0.025});
    auto outline_rgb = drag_id_ == "outline_color" ? drag_value_ : std::array<float,4>{outline.at(0).get<float>(), outline.at(1).get<float>(), outline.at(2).get<float>()};
    tint(muted, "외곽선 색상");
    ImGui::BeginDisabled(!editable);
    ImGui::SetNextItemWidth(-1);
    const bool outline_rgb_changed = ImGui::ColorEdit3("##character.toon.outline", outline_rgb.data(), ImGuiColorEditFlags_Float);
    const bool outline_commit = finish_light("outline_color", outline_rgb_changed, outline_rgb);
    const Json outline_value{outline_rgb[0], outline_rgb[1], outline_rgb[2]};
    record("character.toon.outline_color", "외곽선 색상", editable,
        {{"op","toon_settings"},{"field","outline_color"},{"value",outline_value}}, outline_value, "color");
    ImGui::EndDisabled();
    if (outline_commit) submit({{"op","toon_settings"},{"field","outline_color"},{"value",outline_value}});
    const auto direction = settings.value("light_direction", Json{0.25, 0.5, 1.0});
    auto vector = drag_id_ == "light_direction" ? drag_value_ : std::array<float,4>{direction.at(0).get<float>(), direction.at(1).get<float>(), direction.at(2).get<float>()};
    ImGui::BeginDisabled(!editable);
    ImGui::SetNextItemWidth(-1);
    const bool vector_changed = ImGui::DragFloat3("광원 방향", vector.data(), .01f, -1, 1, "%.2f");
    const bool commit = finish_light("light_direction", vector_changed, vector);
    const Json direction_value{vector[0], vector[1], vector[2]};
    record("character.toon.light_direction", "광원 방향", editable,
        {{"op","toon_settings"},{"field","light_direction"},{"value",direction_value}}, direction_value, "vector3");
    ImGui::EndDisabled();
    if (commit) submit({{"op","toon_settings"},{"field","light_direction"},{"value",direction_value}});
}

void Editor::history()
{
    const auto history = document_.history();
    button("history.undo","실행 취소",Glyph::undo,can_edit() && document_.can_undo(),{{"op","undo"}});
    ImGui::SameLine();
    button("history.redo","다시 실행",Glyph::redo,can_edit() && document_.can_redo(),{{"op","redo"}});
    if (job_.contains("id") && ImGui::CollapsingHeader("최근 작업")) {
        const auto row = [&](const Json& job) {
            const auto status = job.at("status").get<std::string>();
            tint(status == "failed" ? red : status == "succeeded" ? accent : muted,
                 std::format("{}   /   {}   ·   {}   ({:.1f}초)", job.at("project").get<std::string>(),
                     job.at("op").get<std::string>(), job.at("detail").get<std::string>(), job.at("elapsed_ms").get<double>() / 1000.));
            tooltip(job.at("id").get<std::string>());
        };
        row(find_job(job_.at("id")));
        for (const auto& job : recent_jobs_) row(job);
    }
    ImGui::Separator();
    for (const auto& entry : history.at("draft") | std::views::reverse)
        tint(amber,"초안       " + entry.get<std::string>());
    for (const auto& entry : history.at("entries") | std::views::reverse) {
        tint(ink,std::format("r{}       {}    /    {}",entry.at("revision").dump(),entry.at("action").get<std::string>(),
            entry.at("profile").get<std::string>()));
        tooltip(entry.at("project_sha256").get<std::string>());
    }
}

void Editor::console()
{
    if (ImGui::BeginTable("diagnostics",3,ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("UTC",ImGuiTableColumnFlags_WidthFixed,85*theme_.scale);
        ImGui::TableSetupColumn("상태",ImGuiTableColumnFlags_WidthFixed,178*theme_.scale);
        ImGui::TableSetupColumn("내용",ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto& entry : events_ | std::views::reverse) {
            const auto code = entry.at("code").get<std::string>();
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); tint(muted,entry.at("time").get<std::string>());
            ImGui::TableNextColumn(); tint(code.empty() ? accent : red,code.empty() ? "INFO" : code);
            ImGui::TableNextColumn(); ImGui::TextWrapped("%s",entry.at("message").get_ref<const std::string&>().c_str());
        }
        ImGui::EndTable();
    }
}

void Editor::apply_script()
{
    const auto op = gameplay_tab_ ? "gameplay" : "script";
    start_work(op,{},{},{{"op",op},{"expected_sha256",document_.saved.at(op).at("sha256")},
                               {"source",script_text_}});
}

void Editor::script_panel()
{
    if (native_game()) return native_sources();
    const auto s = theme_.scale;
    if (button("script.switch",gameplay_tab_ ? "근접 전투 보기" : "플레이어 로직 보기",
               Glyph::none,!busy() && !script_changed_)) {
        gameplay_tab_ = !gameplay_tab_;
        script_text_ = document_.saved.at(gameplay_tab_ ? "gameplay" : "script").at("source").get<std::string>();
        touch();
    }
    ImGui::SameLine();
    const auto op = gameplay_tab_ ? "gameplay" : "script";
    const auto& script = document_.saved.at(op);
    const bool custom = script.at("origin") == "project";
    const bool enabled = !busy() && !play_.active() && !dirty_ && !closing_;
    const auto& original = script.at("source").get_ref<const std::string&>();
    ImGui::AlignTextToFramePadding();
    strong(theme_,gameplay_tab_ ? "gameplay.luau" : "melee.luau");
    ImGui::SameLine();
    badge(script_changed_ ? "수정 중" : custom ? "프로젝트" : "모듈 기본값",script_changed_ ? amber : accent);
    if (available() > 480*s) ImGui::SameLine();
    if (button("script.apply","검증 후 적용",Glyph::play,enabled && script_changed_,{},true)) apply_script();
    ImGui::SameLine();
    if (button("script.revert","수정 취소",Glyph::undo,enabled && script_changed_)) {
        script_text_ = original;
        script_changed_ = false;
        touch();
    }
    ImGui::SameLine();
    button("script.reset","기본값 복원",Glyph::reload,enabled && !script_changed_ && custom,
        {{"op",op},{"expected_sha256",script.at("sha256")},{"source",nullptr}});
    if (!enabled && !busy()) tint(amber,"게임을 정지하고 장면을 저장한 뒤 스크립트를 편집할 수 있습니다.");
    if ((job_.value("op","") == "script" || job_.value("op","") == "gameplay") && job_.at("status") == "failed") {
        ImGui::PushStyleColor(ImGuiCol_Text,red);
        ImGui::TextWrapped("%s  %s",job_.at("code").get_ref<const std::string&>().c_str(),
            job_.at("detail").get_ref<const std::string&>().c_str());
        ImGui::PopStyleColor();
    }
    const auto size = ImGui::GetContentRegionAvail();
    const auto guide = size.x > 700*s ? 295*s : 0.f;
    ImGui::BeginDisabled(!enabled);
    ImGui::PushFont(theme_.mono,16);
    const auto changed = ImGui::InputTextMultiline("##combat-script",&script_text_,
        {std::max(100.f,size.x-guide),std::max(120.f,size.y)},ImGuiInputTextFlags_AllowTabInput);
    ImGui::PopFont();
    if (changed) {
        script_changed_ = script_text_ != original;
        touch();
    }
    if (ImGui::IsItemActive()) modifying_ = true;
    record("script.source",gameplay_tab_ ? "gameplay_update" : "combat_update",enabled,{},{{"bytes",script_text_.size()},{"changed",script_changed_}},"code");
    ImGui::EndDisabled();
    if (guide) {
        ImGui::SameLine();
        ImGui::BeginChild("api",{0,0});
        tint(aqua,gameplay_tab_ ? "GameplayFrame → GameplayDecision" : "CombatFrame  →  CombatDecision");
        ImGui::TextWrapped("Luau 타입과 실제 Player에서 180틱을 검사한 뒤 프로젝트에 저장합니다.");
        for (const auto& [name,value] : script.at("types").items()) {
            if (ImGui::TreeNode(name.c_str())) {
                ImGui::TextWrapped("%s",value.dump(2).c_str());
                ImGui::TreePop();
            }
        }
        ImGui::EndChild();
    }
}

namespace {
constexpr std::pair<std::string_view, const char*> effort_levels[] = {
    {"none","없음"}, {"minimal","최소"}, {"low","낮음"}, {"medium","중간"}, {"high","높음"},
    {"xhigh","매우 높음"}, {"max","최대"}, {"ultra","울트라"}, {"persistent","지속"}
};
}

void Editor::load_models()
{
    default_model_ = utf8(environment(L"MAHA_CODEX_MODEL"));
    if (default_model_.empty()) default_model_ = "gpt-6-luna";
    auto home = fs::path(environment(L"CODEX_HOME"));
    if (home.empty()) home = fs::path(environment(L"USERPROFILE")) / ".codex";
    std::ifstream file(home / "models_cache.json", std::ios::binary);
    if (file) {
        const auto cache = Json::parse(file, nullptr, false);
        if (cache.contains("models") && cache["models"].is_array()) {
            for (const auto& model : cache["models"]) {
                if (!model.contains("slug") || !model["slug"].is_string() ||
                    (model.contains("visibility") && model["visibility"] != "list")) continue;
                const std::string id = model["slug"];
                if (!valid_model_id(id)) continue;
                ModelOption item{id, id};
                if (model.contains("display_name") && model["display_name"].is_string())
                    item.name = model["display_name"];
                if (model.contains("supported_reasoning_levels") && model["supported_reasoning_levels"].is_array()) {
                    for (const auto& level : model["supported_reasoning_levels"])
                        if (level.contains("effort") && level["effort"].is_string())
                            item.efforts.push_back(level["effort"].get<std::string>());
                }
                model_options_.push_back(std::move(item));
            }
        }
    }
    if (model_options_.empty()) {
        for (const auto& [id, name] : {std::pair{"gpt-6.3-astra","GPT-6.3-Astra"}, {"gpt-6.2-sol","GPT-6.2-Sol"},
                                     {"gpt-6.1-terra","GPT-6.1 Terra"}, {"gpt-6-luna","GPT-6-Luna"}})
            model_options_.push_back({id, name, {"low","medium","high","xhigh"}});
    }
}

const Editor::ModelOption* Editor::selected_model() const
{
    const auto& id = assistant_model_.empty() ? default_model_ : assistant_model_;
    const auto it = std::ranges::find(model_options_, id, &ModelOption::id);
    return it == model_options_.end() ? nullptr : &*it;
}

bool Editor::supports_effort(std::string_view effort) const
{
    if (!std::ranges::any_of(effort_levels, [&](auto level) { return level.first == effort; })) return false;
    const auto* selected = selected_model();
    return !selected || std::ranges::find(selected->efforts, effort) != selected->efforts.end();
}

void Editor::model_picker(bool enabled)
{
    const auto s = theme_.scale;
    const auto* selected = selected_model();
    const auto& current = assistant_model_.empty() ? default_model_ : assistant_model_;
    const auto& label = selected ? selected->name : current;
    const auto width = available();
    const bool stacked = width < 252*s;
    const float model_width = stacked ? width : width - 100*s - ImGui::GetStyle().ItemSpacing.x;
    tint(muted, "AI 모델");
    if (!stacked) {
        ImGui::SameLine(0,0);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + available() - 100*s);
        tint(muted, "추론 강도");
    }
    ImGui::SetNextItemWidth(std::max(50*s,model_width));
    ImGui::SetNextWindowSizeConstraints({std::max(230*s,model_width),0},{FLT_MAX,320*s});
    const bool open = ImGui::BeginCombo("##assistant-model", label.c_str());
    if (open) {
        if (ImGui::IsWindowAppearing()) {
            model_search_.clear();
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##model-search","모델 검색 또는 ID 입력",&model_search_);
        record("assistant.model.search","모델 검색",enabled,{},model_search_,"text");
        ImGui::Separator();
        const auto query = lower(model_search_);
        auto option = [&](const std::string& id, const std::string& name) {
            const bool chosen = assistant_model_ == id;
            ImGui::PushID(id.c_str());
            if (ImGui::MenuItem(name.c_str(), nullptr, chosen)) {
                assistant_model_ = id;
                if (!supports_effort(assistant_effort_)) assistant_effort_.clear();
                save_model();
                touch();
            }
            record(id.empty() ? "assistant.default_model" : "assistant.model." + id,name,enabled,{},chosen,"option");
            ImGui::PopID();
        };
        if (query.empty()) option("", "기본값 · " + default_model_);
        bool found = false;
        for (const auto& item : model_options_) {
            if (!lower(item.name).contains(query) && !lower(item.id).contains(query)) continue;
            option(item.id,item.name);
            found = true;
        }
        if (!found) {
            if (valid_model_id(model_search_)) option(model_search_, "직접 사용 · " + model_search_);
            else tint(muted, "일치하는 모델이 없습니다.");
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",current.c_str());
    record("assistant.model","AI 모델",enabled,{},assistant_model_,"combo");
    if (stacked) tint(muted, "추론 강도");
    else ImGui::SameLine();
    const char* preview = "기본값";
    for (const auto& [id, name] : effort_levels) if (id == assistant_effort_) preview = name;
    ImGui::SetNextItemWidth(stacked ? width : 100*s);
    ImGui::SetNextWindowSizeConstraints({140*s,0},{FLT_MAX,320*s});
    if (ImGui::BeginCombo("##assistant-effort",preview)) {
        const auto option = [&](std::string_view id, const char* name) {
            const bool chosen = assistant_effort_ == id;
            if (ImGui::MenuItem(name, nullptr, chosen)) {
                assistant_effort_ = id;
                save_model();
                touch();
            }
            record("assistant.effort." + std::string(id.empty() ? "default" : id),name,enabled,{},chosen,"option");
        };
        option("", "기본값");
        for (const auto& [id, name] : effort_levels) if (supports_effort(id)) option(id,name);
        ImGui::EndCombo();
    }
    record("assistant.effort","추론 강도",enabled,{},assistant_effort_,"combo");
}

void Editor::assistant()
{
    const auto s = theme_.scale;
    const bool planning = assistant_.valid();
    const bool producing = !assistant_script_job_.empty() && busy() && job_.at("id") == assistant_script_job_;
    const bool running = planning || producing;
    const auto* e = selection();
    auto p = ImGui::GetCursorScreenPos();
    icon(Glyph::sparkle,p + ImVec2(10*s,9*s),accent,19*s);
    ImGui::Dummy({19*s,18*s});
    ImGui::SameLine();
    strong(theme_, "Codex");
    ImGui::SameLine();
    tint(muted, e ? "  /   " + entity_name(*e) : "  /   현재 장면");
    if (ImGui::GetContentRegionAvail().x > 84*s) {
        ImGui::SameLine();
        const bool linked = wiki_.value("share", false);
        if (ImGui::SmallButton(linked ? "Wiki 연동" : "Wiki")) {
            panel("wiki").open = true;
            focus_panel_ = "wiki";
        }
        record("assistant.wiki","프로젝트 Wiki",true,{{"op","panel"},{"panel","wiki"},{"visible",true}});
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(linked ? "기획서와 시스템 노트에서 관련 내용을 참조합니다." : "프로젝트 Wiki 연결과 설정");
            for (const auto& id : wiki_sources_) ImGui::TextUnformatted(id.get_ref<const std::string&>().c_str());
            ImGui::EndTooltip();
        }
    }
    ImGui::BeginDisabled(running || busy());
    model_picker(!running && !busy());
    if (!native_game()) {
        if (ImGui::Checkbox("원화·맞춤 효과에 추가 ChatGPT 사용", &allow_art_)) touch();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pixal3D 원화나 맞춤 그래프가 필요할 때 설명을 ChatGPT로 보내며 구독 사용량이 차감됩니다.\n원화와 4면도 생성 후 칸이 겹치면 4면도만 한 번 더 요청합니다.\n기본 모델과 동작, 이펙트는 명령 해석 후 로컬에서 제작합니다.");
        record("assistant.allow_art","추가 ChatGPT 사용",!running && !busy(),{},allow_art_,"checkbox");
    }
    ImGui::EndDisabled();
    if (model_save_failed_) ImGui::TextWrapped("모델과 추론 설정을 저장할 수 없어 이번 실행에만 적용합니다.");
    const auto remaining = ImGui::GetContentRegionAvail().y;
    const auto attachment_height = (paste_.image ? 48*s : 0) + (paste_.error.empty() ? 0 : 34*s);
    const auto prompt_height = std::clamp(remaining - attachment_height - 94*s,42*s,68*s);
    const auto top_height = std::max(22*s,remaining - 49*s - prompt_height - attachment_height);
    ImGui::BeginChild("chat",{0,top_height});
    if (last_prompt_.empty()) {
        if (const auto* game = native_game()) {
            ImGui::TextWrapped("게임 설정과 장면을 말로 편집하세요.");
            for (const auto& field : game->at("fields")) {
                if (field.at("type") != "integer") continue;
                const auto label = field.at("label").get<std::string>();
                if (button("prompt.setting",(label + " 변경").c_str(),Glyph::settings,!running)) {
                    const auto current = game->at("values").at(field.at("key").get<std::string>()).get<int>();
                    const auto min = field.at("min").get<int>(), max = field.at("max").get<int>();
                    const auto candidate = std::clamp(45,min,max);
                    const auto example = candidate != current ? candidate : current == min ? max : min;
                    prompt_ = label + " 값을 " + std::to_string(example) + "로 바꿔 줘.";
                }
                break;
            }
        } else {
        ImGui::TextWrapped("모델, 동작, 이펙트와 게임 로직을 한 번에 요청하세요.");
        if (button("prompt.compose","검과 공격 동작 만들기",Glyph::sparkle,!running))
            prompt_ = "청록 수정검을 만들어 로봇 플레이어에게 장착하고 검을 휘두르는 동작을 만들어 줘. 좌클릭하면 청록 검격, 적을 맞히면 금빛 파편이 나오게 해 줘.";
        if (button("prompt.prop","소품 만들기",Glyph::cube,!running))
            prompt_ = "금장 장식이 달린 파란색 보물상자를 만들어 (-2, -1.6, 0)에 배치해 줘.";
        if (button("prompt.effect","타격 효과 만들기",Glyph::sparkle,!running))
            prompt_ = "플레이어가 적을 맞힐 때 적의 위치에 0.6초 동안 푸른 번개가 내리도록 해 줘.";
        }
        if (e && button("prompt.inspect","이 오브젝트 설명",Glyph::none,!running)) prompt_ = "선택한 오브젝트와 현재 위치를 알려줘.";
        if (e && available() > 244*s) ImGui::SameLine();
        if (button("prompt.create","큐브 만들기",Glyph::none,!running)) prompt_ = "위치 (0, 0, 0.5)에 큐브를 하나 만들어 줘.";
    } else {
        if (top_height >= 160*s) ImGui::TextWrapped("%s",last_prompt_.c_str());
        if (planning) tint(accent,"현재 상태를 확인하고 있습니다...");
        if (!answer_.empty()) {
            if (!running && !assistant_result_job_.empty() && job_.value("id","") == assistant_result_job_ &&
                job_.at("revision") == revision() && !dirty_ && !play_.active()) {
                button("assistant.play","결과 플레이",Glyph::play,can_edit(),{{"op","play"}},true);
                if (available() > 240*s) ImGui::SameLine();
                button("assistant.undo","실행 취소",Glyph::undo,can_edit() && document_.can_undo(),{{"op","undo"}});
            }
            ImGui::PushStyleColor(ImGuiCol_Text,aqua);
            ImGui::TextWrapped("%s",answer_.c_str());
            ImGui::PopStyleColor();
        }
        if (!assistant_error_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text,red);
            ImGui::TextWrapped("%s",assistant_error_.c_str());
            ImGui::PopStyleColor();
            if (button("assistant.retry","다시 입력",Glyph::reload)) {
                prompt_ = last_prompt_;
                paste_.image = last_image_;
                paste_.error.clear();
            }
        }
        if (top_height < 160*s && ImGui::CollapsingHeader("보낸 요청"))
            ImGui::TextWrapped("%s",last_prompt_.c_str());
        if (provider_.is_object()) {
            const auto& usage = provider_.value("usage",Json::object());
            std::string report = provider_.value("model","");
            if (usage.is_object()) report += "    " + usage.value("input_tokens",Json(0)).dump() + " in   " +
                usage.value("output_tokens",Json(0)).dump() + " out";
            tint(muted,report);
        }
    }
    ImGui::EndChild();
    if (paste_.image) {
        const auto& image = *paste_.image;
        const auto texture = compositor_.preview().image(image.file,256);
        const float scale = 40*s / std::max(image.width,image.height);
        if (texture) ImGui::Image(texture,{image.width*scale,image.height*scale});
        else ImGui::Dummy({40*s,40*s});
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%u × %u",image.width,image.height);
        ImGui::SameLine();
        if (button("assistant.remove_image","제거",Glyph::cross)) {
            paste_.image.reset();
            paste_.error.clear();
        }
    }
    if (!paste_.error.empty()) {
        if (button("assistant.dismiss_image_error","닫기",Glyph::cross)) paste_.error.clear();
        ImGui::SameLine();
        tint(red,paste_.error);
    }
    const auto cursor = ImGui::GetCursorScreenPos();
    paste_.input(prompt_,prompt_height);
    const bool focused = ImGui::IsItemActive();
    record("assistant.prompt","Codex 요청",true,{},{}, "multiline");
    if (prompt_.empty() && !focused)
        ImGui::GetWindowDrawList()->AddText(cursor + ImVec2(9*s,7*s),muted,paste_.image ? "이미지와 함께 보낼 요청을 입력하세요" : "무엇을 바꿀까요?  ·  Ctrl+V 이미지 첨부");
    ImGui::AlignTextToFramePadding();
    tint(muted, "Ctrl + Enter");
    const auto width = ImGui::GetWindowContentRegionMax().x;
    ImGui::SameLine(std::max(width - 92*s,117*s));
    if (producing) {
        button("assistant.cancel","취소",Glyph::cross,cancellable(),{{"op","cancel_job"},{"id",assistant_script_job_}},false,92);
    } else if (planning) {
        if (button("assistant.cancel","취소",Glyph::cross,true,{},false,92)) ask_stop_.request_stop();
    } else {
        const bool enabled = !busy() && !prompt_.empty() && paste_.error.empty() && !closing_ && valid_model();
        if (button("assistant.send","보내기",Glyph::arrow,enabled,{},true,92) ||
            (enabled && focused && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter))) send_ = true;
    }
}

}
