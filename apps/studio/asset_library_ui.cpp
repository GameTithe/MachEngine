#include "asset_ui_internal.hpp"
#include <cmath>
#include <format>
#include <numbers>
#include <set>

namespace maha::studio::asset_ui {
using namespace ui;
namespace {
std::string lower(std::string name)
{
    for (auto& c : name)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return name;
}

std::string tags_of(const Json& asset)
{
    std::string joined;
    for (const auto& value : list(asset, "tags")) {
        if (!value.is_string()) continue;
        if (!joined.empty()) joined += ", ";
        joined += value.get_ref<const std::string&>();
    }
    return joined;
}

Json tags_from(std::string_view input)
{
    auto tags = Json::array();
    while (!input.empty()) {
        const auto end = input.find(',');
        const auto tag = trim(input.substr(0, end));
        if (!tag.empty() && std::find(tags.begin(), tags.end(), tag) == tags.end()) tags.push_back(tag);
        if (end == input.npos) break;
        input.remove_prefix(end+1);
    }
    return tags;
}

void star(ImVec2 centre, float radius, bool filled)
{
    std::array<ImVec2, 10> points;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto r = i % 2 == 0 ? radius : radius*.46f;
        const auto a = (static_cast<float>(i)*.2f - .5f)*std::numbers::pi_v<float>;
        points[i] = centre + ImVec2(std::cos(a)*r, std::sin(a)*r);
    }
    auto* draw = ImGui::GetWindowDrawList();
    if (filled) draw->AddConcavePolyFilled(points.data(), 10, amber);
    else draw->AddPolyline(points.data(), 10, muted, 1.4f, ImDrawFlags_Closed);
}

std::string thumbnail(const Json& version)
{
    for (const auto key : {"thumbnail", "preview", "concept", "image"})
        if (!text(version, key).empty()) return text(version, key);
    return {};
}

bool registered(const Json& version)
{
    return !text(version, "asset_id").empty() && !critical(version) && !flag(version, "stale");
}

const Json& art_at(const Json& queue, const ArtIndex& index, std::size_t n)
{
    const auto [job, item] = index.images.at(n);
    return list(queue.at(job),"artifacts").at(item);
}

std::string art_label(const Json& image)
{
    const auto& stage = text(image,"stage");
    const auto name = stage == "sheet" ? "4면도" : stage == "detail" ? "상세도" : "원화";
    const auto score = number(image,"score",-1);
    return score < 0 ? std::string(name) : std::format("{} {}점",name,score);
}

std::string progress_label(const Json& job)
{
    const auto& status = text(job,"status");
    if (status == "failed") return "생성 실패";
    if (status == "running") return "진행 중";
    if (status == "done") return "완료";
    return "생성 대기";
}

std::string status_label(const std::string& status)
{
    if (status == "approved") return "자동 승인";
    if (status == "usable") return "사용 가능";
    if (status == "repair") return "부분 보정 권장";
    if (status == "regenerate") return "재생성 권장";
    if (status == "blocked") return "등록 차단";
    if (status == "complete") return "완료";
    if (status == "unavailable") return "사용 불가";
    if (status == "skipped") return "생략";
    return "미검증";
}

std::string preferred_picture(const Json& v)
{
    return !text(v,"preview").empty() ? text(v,"preview") : thumbnail(v);
}

void issues(const Json& report)
{
    static constexpr std::pair<std::string_view,const char*> parts[]{
        {"head","머리"},{"hair","머리카락"},{"hands","손"},{"upper","상체"},{"lower","하체"},
        {"body","전체"},{"image","원화"},{"sheet","4면도"}};
    static constexpr std::pair<std::string_view,const char*> actions[]{
        {"review","검사 결과 확인"},{"regenerate_part","부위 다시 생성"},{"regenerate","모델 다시 생성"},
        {"regenerate_sheet","4면도 다시 생성"},{"revise_image","원화 보정"}};
    for (const auto& issue : list(report,"issues")) {
        auto part = text(issue,"part");
        for (auto [key,label] : parts) if (key == part) { part = label; break; }
        const auto& reason = text(issue,"problem");
        const auto& severity = text(issue,"severity");
        wrap((part.empty() ? "" : "["+part+"] ") + (reason.empty() ? text(issue,"code") : reason),
             severity == "critical" ? red : severity == "info" ? muted : amber);
        for (auto [key,label] : actions)
            if (key == text(issue,"action")) tip(label);
    }
}
}

void Frame::select(const Json& asset, const Json& version)
{
    if (data.selected != text(asset,"id")) {
        data.art_image.clear();
        data.art_job.clear();
        data.reference.clear();
        data.compare_source = "concept";
        data.detail = "model";
    }
    data.selected = text(asset,"id");
    data.version = text(version,"id");
}

void Frame::favorite(const Json& asset)
{
    send({{"action","edit"},{"asset",text(asset,"id")},{"favorite",!flag(asset,"favorite")}});
}

void Frame::drag(const Json& asset, const Json& version)
{
    const auto& uuid = text(version, "asset_id");
    if (!popup && ready() && registered(version) && ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(AssetUi::drag_type, uuid.c_str(), uuid.size()+1);
        ImGui::TextUnformatted(text(asset,"name").c_str());
        tint(aqua, "장면에 놓아 배치");
        ImGui::EndDragDropSource();
    }
}

void Frame::update_index()
{
    const auto& assets = list(snapshot, "assets");
    const Json key = {field(snapshot,"revision"), assets.size(), list(snapshot,"queue").size(), data.search, data.category, data.folder,
                      data.favorites, data.sort};
    if (key == data.filter_key && snapshot.contains("revision")) return;
    data.filter_key = key;
    data.filtered.clear();
    // Keep snapshot indices, never references into a replaced worker response.
    data.art.clear();
    const auto& queue = list(snapshot,"queue");
    for (std::size_t i=0; i<queue.size(); ++i) {
        const auto& job = queue[i];
        const auto& asset = text(job,"asset");
        if (asset.empty() || text(job,"kind")=="validate") continue;
        auto [it, fresh] = data.art.try_emplace(asset);
        auto& index = it->second;
        const auto priority = [](const Json& j) {
            const auto& status = text(j,"status");
            return status=="running" ? 2 : status=="pending" ? 1 : 0;
        };
        if (fresh || priority(job)>=priority(queue[index.job])) index.job = i;
        const auto& images = list(job,"artifacts");
        for (std::size_t k=0; k<images.size(); ++k)
            if (!text(images[k],"image").empty()) index.images.emplace_back(i,k);
    }
    // A retry generates new images in the original queue slot. Equal or missing
    // timestamps keep the original order for older projects.
    for (auto& entry : data.art) {
        auto& index = entry.second;
        if (index.images.empty()) continue;
        std::ranges::stable_sort(index.images, {}, [&](const auto& location) -> const std::string& {
            return text(list(queue[location.first],"artifacts")[location.second],"generated_at");
        });
        const auto& status = text(queue[index.job],"status");
        if (status!="running" && status!="pending")
            index.job = index.images.back().first;
    }
    std::set<std::string> folders;
    const auto query = lower(trim(data.search));
    for (std::size_t i=0; i < assets.size(); ++i) {
        const auto& asset = assets[i];
        const auto& folder = text(asset, "folder");
        if (!folder.empty()) folders.insert(folder);
        if (data.favorites && !flag(asset,"favorite")) continue;
        if (!data.category.empty() && text(asset,"category") != data.category) continue;
        if (!data.folder.empty() && data.folder != folder && !folder.starts_with(data.folder+"/")) continue;
        if (!query.empty()) {
            const auto matched = [&](const std::string& value) { return lower(value).find(query) != value.npos; };
            if (!matched(text(asset,"name")) && !matched(tags_of(asset)) && !matched(folder) &&
                !matched(category_label(snapshot,text(asset,"category"))) &&
                !matched(text(current_version(asset),"prompt"))) continue;
        }
        data.filtered.push_back(i);
    }
    std::ranges::sort(data.filtered, [&](auto x, auto y) {
        const auto& a = assets[x];
        const auto& b = assets[y];
        if (data.sort == "name") {
            const auto left = lower(text(a,"name")), right = lower(text(b,"name"));
            if (left != right) return left < right;
        } else if (data.sort == "score") {
            const int left = number(current_version(a),"score",-1), right = number(current_version(b),"score",-1);
            if (left != right) return left > right;
        }
        if (text(a,"updated") != text(b,"updated")) return text(a,"updated") > text(b,"updated");
        return text(a,"id") < text(b,"id");
    });
    data.folders = {{"", "모든 폴더"}};
    for (const auto& folder : folders) data.folders.emplace_back(folder, folder);
}

void Frame::filters(float limit)
{
    const auto width = limit > 0 ? limit : ImGui::GetContentRegionAvail().x;
    const bool narrow = width < 585*s;
    const bool folder = data.folders.size() > 1 || !data.folder.empty();
    const bool filtered = !data.category.empty() || !data.folder.empty() || data.sort != "newest";
    const auto spacing = ImGui::GetStyle().ItemSpacing.x;
    const float options = narrow ? 74*s + spacing*2 : (257 + (folder?125:0))*s + spacing*(folder?4:3);
    entry("search", "검색", data.search, width-options < 175*s ? "에셋 검색" : "이름, 태그, 프롬프트 검색", 1,
          std::max(45*s, width-options));
    ImGui::SameLine();
    const auto origin = ImGui::GetCursorScreenPos();
    const auto h = ImGui::GetFrameHeight();
    if (ImGui::InvisibleButton("##favorite_filter", {34*s,h}, ImGuiButtonFlags_EnableNav))
        data.favorites = !data.favorites;
    star(origin + ImVec2(17*s,h*.5f), 9*s, data.favorites);
    tip(data.favorites ? "모든 에셋 표시" : "즐겨찾기만 표시");
    record("favorites","즐겨찾기",true,"checkbox");
    ImGui::SameLine();
    if (narrow) {
        if (button("filters","",true,false,filtered,40*s,Glyph::settings)) ImGui::OpenPopup("##asset_filters");
        tip("카테고리, 폴더와 정렬");
        if (!ImGui::BeginPopup("##asset_filters")) return;
    }
    auto categories = choices(list(snapshot,"categories"));
    categories.insert(categories.begin(), {"","모든 카테고리"});
    combo("category","카테고리",data.category,categories,(narrow?188:130)*s);
    if (folder) {
        if (!narrow) ImGui::SameLine();
        combo("folder","폴더",data.folder,data.folders,(narrow?188:125)*s);
    }
    if (!narrow) ImGui::SameLine();
    combo("sort","정렬",data.sort,{{"newest","최신순"},{"name","이름순"},{"score","점수순"}},(narrow?188:93)*s);
    if (narrow) ImGui::EndPopup();
}

void Frame::grid(const std::vector<const Json*>& filtered)
{
    if (filtered.empty()) {
        const bool empty = list(snapshot,"assets").empty();
        gap(std::clamp(ImGui::GetContentRegionAvail().y*.25f-32*s, 0.f, 120*s));
        strong(theme, empty ? "첫 모델을 만들어 보세요" : "조건에 맞는 에셋이 없어요");
        if (empty) {
            wrap("설명이나 참고 이미지로 시작할 수 있어요.", muted);
            if (button("new","모델 생성",true,true,false,0,Glyph::sparkle)) {
                data.tab = "generate";
                data.expanded = true;
            }
        } else if (button("reset_filters","필터 초기화")) {
            data.search.clear();
            data.folder.clear();
            data.category.clear();
            data.favorites = false;
        }
        return;
    }
    const ImVec2 region = ImGui::GetContentRegionAvail();
    const auto spacing = ImGui::GetStyle().ItemSpacing;
    const bool compact = region.y < 130*s;
    const bool flat = region.y < 78*s;
    const auto columns = std::max(1, static_cast<int>((region.x+spacing.x) / ((compact?115:155)*s)));
    const auto w = std::max(1.f, std::floor((region.x+spacing.x)/columns-spacing.x));
    const auto h = flat ? std::clamp(region.y-1*s,44*s,53*s) : compact ? std::max(75*s,region.y-2*s)
        : std::min(region.y-2*s,std::clamp(w*.97f,128*s,186*s));
    const auto count = static_cast<int>(filtered.size());
    ImGuiListClipper clipper;
    clipper.Begin((count + columns-1)/columns, h+spacing.y);
    auto* draw = ImGui::GetWindowDrawList();
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            for (int c=0; c<columns && row*columns+c<count; ++c) {
                if (c) ImGui::SameLine();
                const Json& asset = *filtered[row*columns+c];
                const auto& id = text(asset,"id");
                const bool chosen = data.selected == id;
                const auto& v = current_version(asset, chosen ? data.version : "");
                const auto origin = ImGui::GetCursorScreenPos();
                const auto end = origin + ImVec2(w,h);
                ImGui::PushID(id.c_str());
                const bool clicked = ImGui::InvisibleButton("##model", {w,h}, ImGuiButtonFlags_EnableNav);
                const bool hover = ImGui::IsItemHovered();
                const auto star_center = ImVec2(end.x-15*s,origin.y+15*s);
                const bool on_star = hover && !flat && ImGui::IsMouseHoveringRect(star_center-ImVec2(13*s,13*s),
                                                                                 star_center+ImVec2(13*s,13*s));
                if (clicked && on_star && ready()) favorite(asset);
                if ((clicked && !on_star) || (hover && !on_star && ImGui::IsMouseDoubleClicked(0))) {
                    select(asset, v);
                    data.inspect = true;
                    if (region.y < 220*s || ImGui::IsMouseDoubleClicked(0)) data.expanded = true;
                }
                record("asset."+id, text(asset,"name"), true, "asset",
                    {{"op","asset_studio"},{"action","navigate"},{"tab","library"},{"asset",id}});
                draw->AddRectFilled(origin,end,hover ? IM_COL32(49,59,72,255) : IM_COL32(40,46,56,255),6*s);
                const auto picture_min = origin + ImVec2(2*s,2*s);
                const auto picture_max = flat ? origin+ImVec2(50*s,h-2*s) : end-ImVec2(2*s,(compact?25:46)*s);
                const auto art = data.art.find(id);
                const auto& queue = list(snapshot,"queue");
                const auto& job = art==data.art.end() ? v : queue[art->second.job];
                const auto& image = !v.is_null() || art==data.art.end() || art->second.images.empty()
                    ? v : art_at(queue,art->second,art->second.images.size()-1);
                const auto status = progress_label(job);
                const auto color = text(job,"status")=="failed" ? red : sky;
                draw_image(path(thumbnail(image)),picture_min,picture_max,256);
                draw->AddRect(origin,end,chosen ? accent : hover ? muted : line,6*s,chosen ? 2*s : s);
                if (!flat) {
                    draw->AddCircleFilled(star_center,11*s,top);
                    star(star_center,(on_star?9:8)*s,flag(asset,"favorite"));
                    const auto& versions = list(asset,"versions");
                    if (versions.size() > 1 || compact || versions.empty()) {
                        const auto mark = origin + ImVec2(8*s,6*s);
                        const auto label = versions.empty() ? status : compact ? score_label(v) :
                                           std::format("{}개", versions.size());
                        draw->AddRectFilled(mark, mark+ImGui::CalcTextSize(label.c_str())+ImVec2(10*s,4*s),top,4*s);
                        draw->AddText(mark+ImVec2(5*s,2*s),versions.empty() ? color : compact ? score_color(v) : sky,label.c_str());
                    }
                }
                const auto x = origin.x+(flat ? 55 : 9)*s;
                const auto y = end.y-((compact && !flat)?24:45)*s;
                clip_label({x,y},{end.x-6*s,y+23*s},text(asset,"name"),chosen?aqua:ink);
                if (flat || !compact) {
                    const auto stat = !v.is_null() ? score_label(v) : image.is_null() || flat ? status : art_label(image);
                    const auto score_x = end.x - ImGui::CalcTextSize(stat.c_str()).x - 8*s;
                    clip_label({x,y+22*s},{score_x-3*s,end.y-2*s},
                               v.is_null() && image.is_null() ? text(job,"stage") : category_label(snapshot,text(asset,"category")),muted);
                    clip_label({std::max(score_x,x),y+22*s},{end.x,end.y-2*s},stat,v.is_null() ? color : score_color(v));
                }
                if (hover) {
                    const auto help = text(asset,"name") + "  ·  " + (v.is_null() ?
                          status + "  " + text(job,"stage") + "\n" + text(job,"error") :
                          version_label(v) + "  ·  " + score_label(v))
                        + (popup || !registered(v) ? "" : "\n장면으로 끌어 놓아 배치");
                    tip(on_star ? "즐겨찾기 전환" : help.c_str());
                }
                drag(asset,v);
                ImGui::PopID();
            }
        }
    }
}

void Frame::library()
{
    const auto region = ImGui::GetContentRegionAvail();
    const bool split = region.x >= 790*s && region.y >= 270*s && !list(snapshot,"assets").empty();
    const bool only_detail = !split && data.inspect && !data.selected.empty();
    const auto detail_width = std::clamp(region.x*.44f, 385*s, 695*s);
    update_index();
    if (!only_detail) {
        if (ImGui::BeginChild("##asset_browser",{split ? region.x-detail_width-ImGui::GetStyle().ItemSpacing.x : 0,0})) {
            if (!inline_filters) filters();
            update_index();
            const auto& assets = list(snapshot,"assets");
            std::vector<const Json*> filtered;
            filtered.reserve(data.filtered.size());
            bool found = false;
            for (const auto index : data.filtered) {
                if (index >= assets.size()) continue;
                const auto& asset = assets[index];
                found = found || data.selected == text(asset,"id");
                filtered.push_back(&asset);
            }
            if (!found && !filtered.empty() && split) select(*filtered.front(), current_version(*filtered.front()));
            if (ImGui::BeginChild("##asset_cards", {0,0})) grid(filtered);
            ImGui::EndChild();
        }
        ImGui::EndChild();
        if (!split) return;
        ImGui::SameLine();
    }
    const auto& asset = by_id(list(snapshot,"assets"),data.selected);
    if (ImGui::BeginChild("##asset_detail", {0,0}, ImGuiChildFlags_Borders)) {
        if (!split && button("back","목록으로")) data.inspect = false;
        if (!asset.is_null() && (only_detail || !data.filtered.empty())) {
            const auto& version = current_version(asset,data.version);
            data.version = text(version,"id");
            inspector(asset,version);
        } else {
            wrap("선택한 에셋의 모델과 생성 기록을 확인할 수 있어요.",muted);
        }
    }
    ImGui::EndChild();
}

void Frame::artwork(const ArtIndex& index)
{
    const auto& queue = list(snapshot,"queue");
    auto owner = index.job;
    if (!index.images.empty()) {
        const auto last = index.images.size()-1;
        std::size_t selected = last;
        bool follow = true;
        Options images;
        for (std::size_t i=0; i<=last; ++i) {
            const auto& image = art_at(queue,index,i);
            const auto& job = queue[index.images[i].first];
            if (data.art_image==text(image,"image") &&
                (data.art_job.empty() || data.art_job==text(job,"id"))) {
                selected = i;
                follow = false;
            }
            const auto checked = number(image,"score",-1)>=0;
            const auto verdict = !checked ? "미검증" : flag(image,"eligible") ? "통과" : "검수 보류";
            images.emplace_back(std::to_string(i),std::format("{}  ·  {}  ·  {}",i+1,art_label(image),verdict));
        }
        auto choice = images[selected].first;
        if (combo("art.select","생성 이미지",choice,images)) {
            selected = static_cast<std::size_t>(std::ranges::find(images,choice,&Options::value_type::first)-images.begin());
            follow = false;
        }
        if (last>0 || index.images[last].first!=index.job) {
            if (button("art.previous","이전",selected>0)) { --selected; follow = false; }
            ImGui::SameLine();
            if (button("art.next","다음",selected<last)) { ++selected; follow = false; }
            next(110*s);
            if (button("art.latest","최신 보기",true,false,follow)) { selected=last; follow=true; }
        }
        data.displayed_art = text(art_at(queue,index,selected),"image");
        // Multiple attempts can share an input image. Bind retry to the inspected job.
        if (!follow) owner = index.images[selected].first;
        data.art_image = follow ? "" : data.displayed_art;
        data.art_job = follow ? "" : text(queue[owner],"id");
    }
    const auto& job = queue[owner];
    const auto& status = text(job,"status");
    const bool failed = status=="failed";
    badge(progress_label(job).c_str(),failed ? red : sky);
    if (status=="running" || status=="pending") {
        next(125*s);
        wrap(text(job,"stage"),muted);
    }
    if (failed) {
        next(125*s);
        if (button("art.retry","재시도 대기열에 추가",ready()))
            send({{"action","retry"},{"job",text(job,"id")},{"start",false}});
    }
    next(100*s);
    if (button("art.queue","대기열 보기")) {
        data.filter_job.clear();
        data.tab="queue";
    }
    if (index.images.empty()) {
        wrap(failed ? "저장된 이미지가 없습니다." : "첫 이미지가 준비되면 여기에 표시됩니다.",muted);
    } else {
        const auto space = ImGui::GetContentRegionAvail().y;
        picture("art.image",data.displayed_art,std::max(120*s,space-(failed?65:4)*s));
    }
    if (failed) wrap(text(job,"error"),red);
}

void Frame::inspector(const Json& asset, const Json& version)
{
    const auto w = ImGui::GetContentRegionAvail().x;
    const auto& name = text(asset,"name");
    const auto& source = text(version,"model");
    const bool is_current = !version.is_null() && text(asset,"current") == text(version,"id");
    // Reimport detaches the old ID but retains the audited GLB in the version cache.
    const bool detached = text(version,"asset_id").empty();
    const bool can_activate = !is_current && !critical(version) &&
                              (registered(version) || (detached && flag(version,"eligible")));
    ImGui::PushID(text(asset,"id").c_str());
    const auto pos = ImGui::GetCursorScreenPos();
    const auto h = ImGui::GetFrameHeight();
    const auto art = data.art.find(text(asset,"id"));
    const auto score = version.is_null() ? category_label(snapshot,text(asset,"category")) : score_label(version);
    const auto width = std::max(60*s, w - ImGui::CalcTextSize(score.c_str()).x - 28*s);
    ImGui::InvisibleButton("##model_title",{width,h});
    tip(registered(version) && !popup ? "장면에 끌어 놓아 배치" : name.c_str());
    drag(asset,version);
    ImGui::PushFont(theme.bold,0);
    clip_label(pos,pos+ImVec2(width,h),name,ink);
    ImGui::PopFont();
    ImGui::SameLine();
    badge(score.c_str(),score_color(version));

    Options versions;
    for (const auto& v : list(asset,"versions")) {
        auto label = version_label(v);
        if (text(asset,"current") == text(v,"id")) label += "  ·  현재";
        if (flag(v,"best")) label += "  ·  추천";
        versions.emplace_back(text(v,"id"),std::move(label));
    }
    if (!versions.empty()) {
        combo("version","버전",data.version,versions,std::max(75*s,w - 107*s));
        ImGui::SameLine();
        const auto activate = is_current ? "현재 버전" : registered(version) ? "기본 복원" : "등록 · 적용";
        if (button("activate",activate,ready() && can_activate && !running(),false,false,98*s))
            send({{"action","activate"},{"asset",data.selected},{"version",text(version,"id")}});
        tip("이 버전을 등록해 이후 배치의 기본값으로 지정합니다. 이미 배치한 객체는 그대로 유지됩니다.");
    }

    Options details;
    if (!versions.empty()) details.emplace_back("model","3D");
    if (versions.empty() || (art!=data.art.end() && !art->second.images.empty()))
        details.emplace_back("art","원화");
    if (!versions.empty())
        details.insert(details.end(),{{"compare","비교"},{"history","버전"},{"quality","품질"}});
    details.emplace_back("info","정보");
    if (std::ranges::find(details,data.detail,&Options::value_type::first)==details.end())
        data.detail = details.front().first;
    const auto spacing = ImGui::GetStyle().ItemSpacing;
    if (w >= 50*s*details.size()) {
        for (std::size_t i=0; i<details.size(); ++i) {
            const auto& [key,label] = details[i];
            if (i) ImGui::SameLine();
            const auto tab_width = (w + spacing.x)/static_cast<float>(details.size()) - spacing.x;
            if (button("detail."+key,label.c_str(),true,false,data.detail==key,tab_width)) data.detail = key;
        }
    } else {
        combo("detail","보기",data.detail,details);
    }
    if (data.detail=="art") {
        if (art!=data.art.end()) artwork(art->second);
        else wrap("연결된 생성 작업이 없습니다.",muted);
        ImGui::PopID();
        return;
    }
    const auto available = ImGui::GetContentRegionAvail();
    const float body = std::max(255*s, available.y - 2*(h + spacing.y));
    ImGui::PushID(text(version,"id").c_str());
    if (ImGui::BeginChild(data.detail.c_str(), {0,body})) {
        if (data.detail == "model") {
            const auto file = path(source);
            if (!file.empty()) preview.draw(file, running());
            else if (!thumbnail(version).empty()) picture("model_preview",thumbnail(version),body-4*s);
            else wrap("아직 모델이 없습니다. 대기열에서 진행 상태를 확인하세요.",muted);
        } else if (data.detail == "compare") compare(asset,version);
        else if (data.detail == "history") history(asset,version);
        else if (data.detail == "quality") quality(asset,version);
        else metadata(asset,version);
    }
    ImGui::EndChild();
    ImGui::PopID();

    const auto& uuid = text(version,"asset_id");
    const auto metadata_label = std::format("{}    ·    {}    ·    {}", category_label(snapshot,text(asset,"category")),
        number(version,"triangles") ? std::format("{} 삼각형",number(version,"triangles")) : "삼각형 수 미확인",
        number(version,"texture") ? std::format("{} px",number(version,"texture")) : "해상도 미확인");
    const auto info = ImGui::GetCursorScreenPos();
    ImGui::Dummy({w,h});
    clip_label(info,info+ImVec2(w,h),metadata_label,muted);
    tip(metadata_label.c_str());
    if (flag(version, "reimport")) {
        if (button("reimport","다시 가져오기",ready() && saved && !running(),true))
            send({{"op","asset_reimport"},{"asset_id",uuid},{"expected_key",text(version,"key")}});
        tip(saved ? "원본이나 변환기가 바뀌었습니다. 기존 ID를 유지해 다시 가져옵니다."
                  : "장면을 먼저 저장하면 다시 가져올 수 있습니다.");
    } else {
        if (button("place","장면에 배치",ready() && registered(version),true,false,0,Glyph::plus))
            send({{"op","scene"},{"field","create_asset"},{"value",{{"asset_id",uuid},{"translation",data.position}}}});
        if (!registered(version)) tip("검증한 버전을 등록한 뒤 배치할 수 있어요.");
        else tip("정보 탭에서 배치 위치를 바꿀 수 있어요.");
    }
    next(80*s);
    if (button("regenerate","재생성",!text(version,"prompt").empty() || !text(version,"image").empty()))
        begin_variant(asset,version,false);
    tip("같은 에셋의 새 버전 만들기");
    next(100*s);
    if (button("variation","변형 생성",!thumbnail(version).empty() || !text(version,"prompt").empty()))
        begin_variant(asset,version,true);
    tip("이 버전을 참고해 별도 에셋 만들기");
    ImGui::PopID();
}

void Frame::metadata(const Json& asset, const Json& version)
{
    auto& draft = data.metadata[data.selected];
    const auto edit = [&](MetadataField& field, const std::string& current,
                          const char* id, const char* label, const char* hint) {
        // InputText owns a buffer while focused. Preserve it and the baseline
        // until the field is idle, or the worker acknowledges exactly this value.
        if ((!field.editing && field.original == field.value) || field.value == current)
            field.original = field.value = current;
        tint(muted,label);
        entry(id,label,field.value,hint);
        field.editing = ImGui::IsItemActive();
    };
    const auto& name = text(asset,"name");
    const auto& folder = text(asset,"folder");
    const auto tags = tags_of(asset);
    edit(draft.name,name,"name","이름","에셋 이름");
    edit(draft.folder,folder,"edit_folder","폴더","마을/상점");
    edit(draft.tags,tags,"tags","태그","태그를 쉼표로 구분해 주세요");

    Json patch = Json::object();
    if (draft.name.value != draft.name.original && trim(draft.name.value) != name)
        patch["name"] = trim(draft.name.value);
    if (draft.folder.value != draft.folder.original) {
        auto normalized = trim(draft.folder.value);
        std::ranges::replace(normalized,'\\','/');
        const auto first = normalized.find_first_not_of('/');
        normalized = first == normalized.npos ? "" : normalized.substr(first,normalized.find_last_not_of('/')-first+1);
        if (normalized != folder) patch["folder"] = normalized;
    }
    if (draft.tags.value != draft.tags.original) {
        const auto changed = tags_from(draft.tags.value);
        if (changed != list(asset,"tags")) patch["tags"] = changed;
    }

    std::vector<std::pair<MetadataField*, std::string>> conflicts;
    const auto check_field = [&](MetadataField& field, const char* key, const char* label, const std::string& current) {
        if (patch.contains(key) && field.original != current) {
            conflicts.emplace_back(&field,current);
            wrap(std::string("외부에서 바뀐 ") + label + "  ·  " + (current.empty() ? "(비어 있음)" : current),amber);
        }
    };
    check_field(draft.name,"name","이름",name);
    check_field(draft.folder,"folder","폴더",folder);
    check_field(draft.tags,"tags","태그",tags);
    if (!conflicts.empty()) {
        const bool keep = button("edit.keep","내 입력 유지",!pending);
        next(145*s);
        const bool use_latest = button("edit.latest","외부 변경 사용",!pending);
        if (keep || use_latest) {
            for (auto& [field, current] : conflicts) {
                field->original = current;
                if (use_latest) field->value = current;
            }
        }
    }
    const bool dirty = !patch.empty();
    const bool can_save = ready() && dirty && conflicts.empty() && !trim(draft.name.value).empty();
    if (button("save","저장",can_save,true,false,0,Glyph::save)) {
        if (patch.contains("name")) draft.name.value = text(patch,"name");
        if (patch.contains("folder")) draft.folder.value = text(patch,"folder");
        if (patch.contains("tags")) draft.tags.value = tags_of(patch);
        patch.update({{"action","edit"},{"asset",data.selected}});
        send(std::move(patch));
    }
    next(107*s);
    if (button("favorite","즐겨찾기",ready(),false,flag(asset,"favorite"))) favorite(asset);
    next(87*s);
    if (button("cancel_edit","되돌리기",dirty)) data.metadata.erase(data.selected);

    ImGui::SeparatorText("장면 배치 위치");
    ImGui::SetNextItemWidth(-1);
    ImGui::DragFloat3("##placement",data.position.data(),.05f,-10000,10000,"%.2f m", ImGuiSliderFlags_AlwaysClamp);
    record("position","장면 배치 위치",true,"vector3");
    ImGui::SeparatorText("생성 정보");
    const auto& style = field(version,"style");
    wrap(style_label(style),aqua);
    if (!style.empty() && ImGui::TreeNode("생성 당시 스타일")) {
        for (const auto& [key,label] : std::array<std::pair<const char*,const char*>,6>{{
            {"art","화풍"},{"proportions","신체 비율"},{"material","재질"},
            {"palette","색상"},{"detail","디테일"},{"description","추가 지침"}}}) {
            if (!text(style,key).empty()) wrap(std::string(label)+"    "+text(style,key),muted);
        }
        const auto& images = list(style,"images");
        if (!images.empty() && ImGui::BeginTable("##references",3)) {
            for (std::size_t i=0; i<std::min<std::size_t>(images.size(),3); ++i) if (images[i].is_string()) {
                ImGui::TableNextColumn();
                picture("original."+std::to_string(i),images[i].get_ref<const std::string&>(),85*s);
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }
    if (!text(version,"generator").empty()) wrap("생성기  " + text(version,"generator"),muted);
    if (field(version,"seed").is_number()) wrap("시드  " + field(version,"seed").dump(),muted);
    if (!text(version,"created").empty()) wrap("생성일  " + text(version,"created"),muted);
    if (!text(version,"asset_id").empty()) wrap("AssetDB  " + text(version,"asset_id"),muted);
    if (!text(version,"model").empty()) wrap(text(version,"model"),muted);
    if (!text(version,"prompt").empty()) {
        wrap(text(version,"prompt"));
        if (button("copy_prompt","프롬프트 복사")) ImGui::SetClipboardText(text(version,"prompt").c_str());
    }
}

void Frame::history(const Json& asset, const Json& version)
{
    const auto& versions = list(asset,"versions");
    std::vector<const Json*> ordered;
    for (const auto& v : versions) ordered.push_back(&v);
    std::ranges::sort(ordered, [](const auto* a, const auto* b){ return number(*a,"number") > number(*b,"number"); });
    if (ordered.empty()) wrap("완성된 버전이 없습니다.",muted);
    for (const auto* v : ordered) {
        const auto& id = text(*v,"id");
        const auto start = ImGui::GetCursorScreenPos();
        const auto size = ImVec2(std::max(20*s,ImGui::GetContentRegionAvail().x),72*s);
        ImGui::PushID(id.c_str());
        if (ImGui::InvisibleButton("##version", size, ImGuiButtonFlags_EnableNav)) data.version = id;
        if (ImGui::IsItemVisible()) {
            const auto selected = text(version,"id") == id;
            record("version."+id,version_label(*v),true,"version",
                   {{"op","asset_studio"},{"action","navigate"},{"asset",data.selected},{"version",id}});
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(start,start+size,ImGui::IsItemHovered()? line : inset,6*s);
            draw_image(path(thumbnail(*v)),start+ImVec2(4*s,4*s),start+ImVec2(68*s,68*s),256);
            if (selected) draw->AddRect(start,start+size,accent,6*s,1.5f*s);
            auto title = version_label(*v);
            if (text(asset,"current") == id) title += "  ·  현재";
            if (flag(*v,"best")) title += "  ·  추천";
            const auto a = start+ImVec2(78*s,6*s);
            const auto right = start.x+size.x-8*s;
            clip_label(a,{right,a.y+21*s},title,selected?aqua:ink);
            const auto detail = score_label(*v) + "  ·  " + status_label(text(*v,"status"))
                + (registered(*v) ? "  ·  등록됨" : "");
            clip_label(a+ImVec2(0,21*s),{right,a.y+42*s},detail,score_color(*v));
            clip_label(a+ImVec2(0,42*s),{right,a.y+63*s},text(*v,"created"),muted);
            tip("버전 선택 후 기본 지정, 비교 또는 장면 배치");
            drag(asset,*v);
        }
        ImGui::PopID();
    }
}

void Frame::quality(const Json& asset, const Json& version)
{
    const auto& q = field(version,"quality");
    const auto& visual = field(q,"visual");
    const auto& source = text(version,"model");
    badge(status_label(text(version,"status")).c_str(),score_color(version));
    if (number(q,"local_score",-1)>=0) {
        next(100*s);
        tint(muted,std::format("로컬   {}점",number(q,"local_score")));
    }
    next(144*s);
    tint(muted,"GPT 평가   " + (number(visual,"score",-1)>=0 ?
        std::format("{}점",number(visual,"score")) : status_label(text(visual,"status"))));
    if (number(q,"local_score",-1)<0)
        wrap("이 버전에는 로컬 품질 검사 기록이 없습니다.",muted);
    if (text(visual,"status")=="skipped")
        wrap(flag(visual,"requested") ? "로컬 검사에서 심각한 문제가 발견되어 GPT 검증을 생략했습니다."
                                      : "GPT 시각 검증을 끄고 로컬 검사만 진행했습니다.",muted);
    if (critical(version)) wrap("치명적인 오류가 있어 자동 등록과 배치를 차단했습니다.", red);
    if (!text(visual,"error").empty()) wrap(text(visual,"error"),amber);
    for (const auto& [key, label] : std::array<std::pair<const char*,const char*>,4>{{
        {"identity","원화 일치"}, {"geometry","형태"}, {"texture","텍스처"}, {"consistency","일관성"}}}) {
        const int score = number(visual,key,number(field(visual,"scores"),key,-1));
        if (score >= 0) {
            const auto value = std::format("{}    {}점",label,score);
            ImGui::ProgressBar(std::clamp(score/100.f,0.f,1.f), ImVec2(-1,23*s), value.c_str());
        }
    }
    if (!list(q,"issues").empty()) {
        ImGui::SeparatorText("발견한 문제");
        issues(q);
    }
    for (const auto& repair : list(version,"repairs"))
        if (repair.is_string()) wrap("복구  ·  " + repair.get<std::string>(), aqua);
    const auto& history = list(q,"history");
    if (!history.empty() && ImGui::TreeNode("자동 복구 과정")) {
        for (std::size_t i = 0; i < history.size(); ++i) {
            const auto& item = history[i];
            wrap(std::format("대안 {}   ·   {}점   ·   {}", i+1, number(item,"score",-1),
                status_label(text(item,"status"))),score_color(item));
            const auto& views = list(item,"renders");
            if (!views.empty() && views.front().is_string())
                picture("recovery." + std::to_string(i),views.front().get_ref<const std::string&>(),120*s);
            issues(item);
        }
        ImGui::TreePop();
    }
    const auto& images = list(q,"images");
    if (!images.empty() && ImGui::TreeNode("원화와 4면도 검사 기록")) {
        for (const auto& entry : images) {
            const auto stage = text(entry,"stage") == "sheet" ? "4면도" : "원화";
            wrap(std::format("{}    ·    {}    ·    {}",stage,score_label(entry),
                status_label(text(entry,"status"))),score_color(entry));
            issues(entry);
        }
        ImGui::TreePop();
    }
    const auto& renders = list(q,"renders");
    if (!renders.empty()) {
        ImGui::SeparatorText("검증 렌더");
        if (ImGui::BeginTable("##directions",3)) {
            constexpr std::array directions{"정면","왼쪽","뒷면","오른쪽","위","아래"};
            for (std::size_t i=0; i<std::min(renders.size(),directions.size()); ++i) if (renders[i].is_string()) {
                ImGui::TableNextColumn();
                tint(muted,directions[i]);
                picture("view." + std::to_string(i),renders[i].get_ref<const std::string&>(),84*s);
            }
            ImGui::EndTable();
        }
    }
    ImGui::SeparatorText("다시 검사");
    if (!lower(source).ends_with(".glb")) {
        wrap("품질 검사는 GLB 모델만 지원해요.",muted);
        return;
    }
    check("review.visual","GPT 시각 검증",data.review_visual);
    next(129*s);
    check("review.repair","자동 복구",data.review_repair);
    if (data.review_visual) wrap("검사 시작 시 설명과 원화, 여러 방향의 모델 이미지를 ChatGPT에 보냅니다.",muted);
    if (data.review_repair) wrap("로컬에서 원본을 보존하고 안전하게 고칠 수 있는 문제만 보정합니다.",muted);
    wrap("검사 결과는 새 버전으로 저장합니다. 대기열에서 결과를 연 뒤 ‘등록 · 적용’을 눌러야 현재 버전이 바뀝니다.",muted);
    if (button("validate","검사 시작",ready() && !running(),true))
        send({{"action","validate"},{"asset",text(asset,"id")},{"version",text(version,"id")},
              {"visual",data.review_visual},{"repair",data.review_repair}});
}

void Frame::compare(const Json& asset, const Json& version)
{
    Options options, versions;
    for (const auto& [key,label] : std::array<std::pair<const char*,const char*>,3>{{
        {"concept","원화"}, {"image","입력 이미지"}, {"sheet","4면도"}}})
        if (!text(version,key).empty()) options.emplace_back(key,label);
    for (const auto& v : list(asset,"versions"))
        if (text(v,"id") != text(version,"id")) versions.emplace_back(text(v,"id"),version_label(v));
    if (!versions.empty()) options.emplace_back("version","다른 버전");
    if (options.empty()) {
        wrap("비교할 원화나 다른 버전이 없습니다.",muted);
        return;
    }
    if (std::ranges::none_of(options,[&](const auto& v){return v.first==data.compare_source;}))
        data.compare_source = options.front().first;
    combo("compare.source","비교 대상",data.compare_source,options);
    const Json* other = nullptr;
    if (data.compare_source == "version") {
        if (std::ranges::none_of(versions,[&](const auto& v){return v.first==data.reference;}))
            data.reference = versions.front().first;
        combo("compare.version","비교 버전",data.reference,versions);
        other = &by_id(list(asset,"versions"),data.reference);
    }
    const auto left = other ? preferred_picture(*other) : text(version,data.compare_source.c_str());
    const auto h = std::clamp(ImGui::GetContentRegionAvail().y-62*s, 130*s, 360*s);
    if (ImGui::BeginTable("##comparison",2,ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableNextColumn();
        tint(muted,other ? version_label(*other) : "기준 이미지");
        picture("compare.before",left,h);
        if (other) tint(score_color(*other),score_label(*other));
        ImGui::TableNextColumn();
        tint(aqua,version_label(version));
        picture("compare.after",preferred_picture(version),h);
        tint(score_color(version),score_label(version));
        ImGui::EndTable();
    }
}
} // namespace maha::studio::asset_ui
