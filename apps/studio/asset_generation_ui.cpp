#include "asset_ui_internal.hpp"
#include <format>

namespace maha::studio::asset_ui {
using namespace ui;
namespace {
Json item(const Generate& draft)
{
    Json result{{"category",draft.category},{"name",trim(draft.name)},{"prompt",trim(draft.prompt)},
                {"image",draft.image},{"count",draft.attempts},{"visual",draft.visual},{"repair",draft.repair}};
    if (!draft.asset.empty()) result["asset"] = draft.asset;
    if (!draft.version.empty()) result["version"] = draft.version;
    if (!draft.style.empty()) result["style_id"] = draft.style;
    if (draft.variation) result["variation"] = true;
    return result;
}

void clear_item(Generate& draft)
{
    draft.name.clear();
    draft.prompt.clear();
    draft.image.clear();
    draft.origin.clear();
    draft.version.clear();
    draft.asset.clear();
    draft.variation = false;
    draft.local_image = false;
}

const char* job_state(const std::string& status)
{
    if (status == "running") return "진행 중";
    if (status == "failed") return "실패";
    if (status == "done") return "완료";
    return "대기";
}

void send_notice(bool generates, bool review)
{
    if (!generates && !review) {
        wrap("대기 중인 검사·등록은 이 PC에서 처리합니다. ChatGPT로 보내는 내용이 없습니다.",muted);
        return;
    }
    if (generates) wrap("이미지 생성에는 프롬프트와 참고 이미지를 ChatGPT로 보냅니다.",muted);
    if (review) wrap("GPT 시각 검사를 선택한 작업은 설명과 원화·검사 이미지를 ChatGPT로 보냅니다.",muted);
    tip("이 PC에 로그인한 Codex 계정과 해당 계정의 사용 한도를 이용합니다.");
}

std::string reference_image(const Json& version)
{
    for (auto key : {"concept","image","preview","thumbnail"})
        if (!text(version,key).empty()) return text(version,key);
    return {};
}
}

void QueueIndex::update(const Json& snapshot)
{
    const auto& queue = list(snapshot,"queue");
    const auto& changed = field(snapshot,"revision");
    if (!changed.is_null() && revision==changed && all.size()==queue.size()) return;
    revision = changed;
    active.clear();
    pending.clear();
    failed.clear();
    done.clear();
    generates = review = false;
    for (std::size_t i=0; i<queue.size(); ++i) {
        const auto& status = text(queue[i],"status");
        if (status=="running") active.push_back(i);
        else if (status=="pending") {
            pending.push_back(i);
            if (!flag(queue[i],"publish_retry")) {
                const auto& kind = text(queue[i],"kind");
                generates |= kind!="validate";
                review |= kind!="style" && flag(queue[i],"visual");
            }
        } else if (status=="failed") failed.push_back(i);
        else done.push_back(i);
    }
    // Keep scheduled work in execution order. Recent failures and results follow it.
    std::ranges::reverse(failed);
    std::ranges::reverse(done);
    all.clear();
    all.reserve(queue.size());
    for (const auto* group : {&active,&pending,&failed,&done})
        all.insert(all.end(),group->begin(),group->end());
}

void Frame::reconcile()
{
    data.jobs.update(snapshot);
    const auto& styles = list(snapshot,"styles");
    auto& style = data.style;
    if (style.id.empty() && !styles.empty()) {
        const auto& active = by_id(styles, text(snapshot,"active_style"));
        style.load(active.is_null() ? styles.front() : active);
    }
    if (data.awaiting.is_null()) return;
    if (pending) {
        data.requested = ImGui::GetTime();
        return;
    }
    if (!text(snapshot,"error").empty() || ImGui::GetTime()-data.requested > 5) {
        data.awaiting = nullptr;
        return;
    }
    // A failed request or a newer draft must never clear the user's inputs.
    if (text(data.awaiting,"action") == "enqueue") {
        const auto& queue = list(snapshot,"queue");
        if (queue.size() <= data.previous_count) return;
        if (item(data.generate) == field(data.awaiting,"item")) {
            clear_item(data.generate);
            if (flag(data.awaiting,"start") && data.tab == "generate") {
                data.filter_job.clear();
                data.tab = "queue";
            }
        }
    } else {
        const auto& saved = flag(data.awaiting,"duplicate") ?
            by_id(styles,text(snapshot,"active_style")) : by_id(styles,text(data.awaiting,"id"));
        if (saved.is_null()) return;
        if (flag(data.awaiting,"duplicate") ? styles.size() <= data.previous_count :
            number(saved,"version") <= number(data.awaiting,"version")) return;
        if (style.json() == field(data.awaiting,"style")) style.load(saved);
    }
    data.awaiting = nullptr;
}

void Frame::begin_variant(const Json& asset, const Json& version, bool variation)
{
    const auto image = variation ? reference_image(version) : text(version,"image");
    if (!image.empty() && reference_path(image).empty()) {
        data.notice = "기준 이미지 경로가 잘못되었습니다. 라이브러리를 새로고침하세요.";
        return;
    }
    auto& form = data.generate;
    clear_item(form);
    data.notice.clear();
    form.asset = text(asset,"id");
    form.variation = variation;
    form.category = text(asset,"category");
    form.prompt = text(version,"prompt");
    form.origin = text(asset,"name") + "  ·  " + version_label(version);
    form.image = image;
    form.version = variation ? text(version,"id") : "";
    form.name = text(asset,"name") + (variation ? " 변형" : "");
    form.style = variation ? "" : text(field(version,"style"),"id");
    form.bulk = false;
    data.tab = "generate";
}

void Frame::generation()
{
    const auto width = ImGui::GetContentRegionAvail().x;
    const bool split = width >= 755*s;
    const float left = split ? std::clamp(width*.5f,380*s,630*s) : 0;
    if (ImGui::BeginChild("##generation_form",{left,0},ImGuiChildFlags_Borders)) generation_form();
    ImGui::EndChild();
    if (split) {
        ImGui::SameLine();
        if (ImGui::BeginChild("##generation_queue",{0,0},ImGuiChildFlags_Borders)) history_queue(true);
        ImGui::EndChild();
    }
}

void Frame::generation_form()
{
    auto& form = data.generate;
    const float width = ImGui::GetContentRegionAvail().x;
    const float space = ImGui::GetStyle().ItemSpacing.x;
    const float half = std::max(28*s, (width-space)*.5f);
    if (button("form.single","개별",true,false,!form.bulk,half)) form.bulk = false;
    ImGui::SameLine();
    if (button("form.bulk","벌크",true,false,form.bulk,half)) form.bulk = true;
    const auto& categories = list(snapshot,"categories");
    const auto& styles = list(snapshot,"styles");
    const bool attached = !form.asset.empty();
    if (attached) {
        wrap((form.variation ? "변형 생성    " : "새 버전    ") + form.origin,aqua);
        if (button("form.detach","별도 에셋으로 변경")) {
            form.asset.clear();
            form.version.clear();
            form.origin.clear();
            form.variation = false;
        }
    } else {
        wrap(form.bulk ? "항목별로 시도 횟수를 정해 대기열에 추가하세요. 작업은 순서대로 진행됩니다."
                       : "프롬프트나 이미지 하나만 있어도 시작할 수 있어요.",muted);
    }
    if (!attached && by_id(categories,form.category).is_null() && !categories.empty())
        form.category = text(categories.front(),"id");

    ImGui::SeparatorText("모델");
    if (attached) {
        ImGui::AlignTextToFramePadding();
        tint(aqua,category_label(snapshot,form.category));
    } else {
        combo("form.category","카테고리",form.category,choices(categories),width < 300*s ? -1 : half);
    }
    tip(text(by_id(categories,form.category),"hint").c_str());
    if (width >= 300*s) ImGui::SameLine();
    Options presets;
    const auto& original = field(current_version(by_id(list(snapshot,"assets"),form.asset),form.version),"style");
    const bool inherit = !form.version.empty() && !original.empty();
    const auto& base = inherit ? original : by_id(styles,text(snapshot,"active_style"));
    presets.emplace_back("",std::string(inherit ? "원본  ·  " : "프로젝트  ·  ") + style_label(base));
    for (const auto& style : styles) presets.emplace_back(text(style,"id"),style_label(style));
    combo("form.style","스타일",form.style,presets);
    tip("선택한 스타일의 설정과 이미지가 각 시도에 함께 저장됩니다.");
    const auto& hint = text(by_id(categories,form.category),"hint");
    if (!hint.empty()) wrap(hint,muted);
    if (!attached || form.variation)
        entry("form.name","에셋 이름",form.name,"이름 (선택)    ·    비우면 자동으로 정합니다");
    tint(muted,"프롬프트");
    entry("form.prompt","프롬프트",form.prompt,"",4);

    const bool image = !form.image.empty();
    if (image) {
        picture("form.reference",form.image,112*s,form.local_image);
        tip(form.image.c_str());
    }
    if (button("form.image",image ? "이미지 교체" : "참고 이미지 추가",true,false,false,
               image ? half : std::max(1.f,width),Glyph::file)) {
        if (const auto selected = choose_image(); !selected.empty()) {
            form.local_image = true;
            form.image = selected;
        }
    }
    if (image) {
        ImGui::SameLine();
        if (button("form.clear","이미지 제거",true,false,false,half)) {
            form.image.clear();
            form.local_image = false;
            form.version.clear();
        }
    }
    gap(2*s);
    ImGui::AlignTextToFramePadding();
    tint(muted,"시도 횟수");
    next(128*s);
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x,145*s));
    ImGui::InputInt("##attempts",&form.attempts,1,5);
    form.attempts = std::clamp(form.attempts,1,99);
    record("form.count","시도 횟수",true,"integer");
    tip("1~99회 중 선택하세요. 각 시도는 다른 시드로 생성하며 검증을 통과한 최상의 결과를 추천합니다.");
    check("form.visual","GPT 시각 검증",form.visual);
    next(128*s);
    check("form.repair","자동 복구",form.repair);
    tip("시도마다 최대 두 번까지 문제가 발견된 부분을 복구합니다.");
    if (!form.bulk) send_notice(true,form.visual);
    const bool valid = (!trim(form.prompt).empty() || !form.image.empty()) &&
                       !by_id(categories,form.category).is_null();
    const bool available = ready() && data.awaiting.is_null() && valid && (form.bulk || !running());
    const auto label = std::format("{}    ·    {}회",form.bulk ? "대기열에 추가" : "생성 시작",form.attempts);
    if (button("form.submit",label.c_str(),available,true,false,std::max(1.f,width),
               form.bulk ? Glyph::plus : Glyph::sparkle)) {
        const auto request = item(form);
        data.requested = ImGui::GetTime();
        data.previous_count = list(snapshot,"queue").size();
        data.awaiting = {{"action","enqueue"},{"item",request},{"start",!form.bulk}};
        send({{"action","enqueue"},{"items",Json::array({request})},{"start",!form.bulk}});
    }
    if (!valid) tip("프롬프트나 이미지를 입력하고 카테고리를 선택하세요.");
    else if (!form.bulk && running()) tip("현재 작업이 끝날 때까지 기다리거나 벌크 대기열에 추가하세요.");
    if (form.bulk && button("form.queue","대기열 보기",true,false,false,std::max(1.f,width)))
        data.tab = "queue";
}

void Frame::history_queue(bool side)
{
    const auto& queue = list(snapshot,"queue");
    const float width = ImGui::GetContentRegionAvail().x;
    const bool small = width < 430*s;
    const auto spacing = ImGui::GetStyle().ItemSpacing;
    const auto& jobs = data.jobs;
    const auto waiting = jobs.pending.size(), failures = jobs.failed.size();
    const auto complete = jobs.done.size(), active = jobs.active.size();
    const bool paused = flag(snapshot,"paused");
    const auto title = running() ? paused ? "현재 작업을 마치면 중지" : "생성 중" :
                       paused && waiting ? "일시 정지" : "작업 대기열";
    ImGui::AlignTextToFramePadding();
    strong(theme,title);
    next(124*s);
    tint(muted,std::format("완료 {}   ·   실패 {}",complete,failures));
    const auto run = std::format("대기 {}건 {}",waiting,paused ? "재개" : "실행");
    if (waiting && !running()) send_notice(jobs.generates,jobs.review);
    if (running()) {
        if (button("queue.pause",paused ? "정지 요청됨" : "일시 정지",!pending && !sent && !paused,
                   false,false,0,Glyph::pause)) send({{"action","pause"}});
        tip("현재 작업은 끝까지 진행합니다. 나머지는 대기열에 남습니다.");
    } else {
        if (button("queue.run",run.c_str(),ready() && waiting > 0,true,false,0,Glyph::play))
            send({{"action","run"}});
        tip("아래 필터와 상관없이 대기 중인 모든 작업을 순서대로 실행합니다.");
    }
    next(120*s);
    combo("queue.filter","작업 상태",data.filter_job,{
        {"",std::format("전체 {}",queue.size())},{"running",std::format("진행 중 {}",active)},
        {"pending",std::format("대기 {}",waiting)},{"failed",std::format("실패 {}",failures)},
        {"done",std::format("완료 {}",complete)}},std::min(155*s,ImGui::GetContentRegionAvail().x));
    if (!side && !small) {
        next(125*s);
        if (button("queue.add","항목 추가",true,false,false,0,Glyph::plus)) {
            data.generate.bulk = true;
            data.tab = "generate";
        }
    }
    if (queue.empty()) {
        ImGui::Separator();
        gap(8*s);
        wrap("대기 중인 작업이 없습니다.",ink);
        wrap("같은 항목을 여러 번 시도하면 후보별 평가와 추천 버전을 라이브러리에서 확인할 수 있어요.",muted);
        if (!side && button("queue.new","새 에셋 만들기",true,true,false,0,Glyph::sparkle)) data.tab = "generate";
        return;
    }
    const auto& visible = data.filter_job=="running" ? jobs.active : data.filter_job=="pending" ? jobs.pending
        : data.filter_job=="failed" ? jobs.failed : data.filter_job=="done" ? jobs.done : jobs.all;
    if (visible.empty()) {
        gap(8*s);
        wrap("선택한 상태의 작업이 없습니다.",muted);
        return;
    }
    if (ImGui::BeginChild("##queue_jobs",{0,0})) {
        const float height = 87*s;
        ImGuiListClipper rows;
        rows.Begin(static_cast<int>(visible.size()),height+spacing.y);
        while (rows.Step()) for (int row=rows.DisplayStart; row<rows.DisplayEnd; ++row) {
            const auto& job = queue[visible[row]];
            const auto& id = text(job,"id");
            const auto& status = text(job,"status");
            const bool failed = status == "failed", done = status == "done";
            const auto& binding = text(job,"version");
            const auto& images = list(job,"artifacts");
            const bool art = !images.empty() && !text(images.back(),"image").empty();
            const auto& asset = by_id(list(snapshot,"assets"),done || art || !binding.empty() ? text(job,"asset") : "");
            const auto& versions = list(asset,"versions");
            const auto match = std::ranges::find_if(versions,[&](const Json& v) {
                if (!binding.empty()) return text(v,"id")==binding;
                return text(v,"job")==id || (!text(job,"group").empty() && text(v,"group")==text(job,"group")
                                             && number(v,"attempt")==number(job,"attempt"));
            });
            const auto& version = match==versions.end() ? current_version(asset) : *match;
            const bool inspect = !version.is_null() && (done || (failed && match!=versions.end()));
            const bool show_art = !inspect && art && !asset.is_null();
            const bool style = text(job,"kind")=="style";
            const bool validation = text(job,"kind")=="validate";
            const auto pos = ImGui::GetCursorScreenPos();
            const auto size = ImVec2(std::max(1.f,ImGui::GetContentRegionAvail().x),height);
            const auto right = pos.x+size.x;
            const auto status_color = failed ? red : done ? aqua : status=="running" ? sky : muted;
            const auto prefix = "job." + id;
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(pos,pos+size,inset,6*s);
            draw->AddRectFilled(pos,pos+ImVec2(3*s,size.y),status_color,2*s);
            ImGui::PushID(id.c_str());
            const float x = size.x > 320*s ? 90*s : 11*s;
            if (x > 11*s) {
                const auto& thumb = style && done ? text(job,"preview") :
                    (inspect && !text(version,"thumbnail").empty() ? text(version,"thumbnail") :
                     show_art ? text(images.back(),"image") : text(job,"image"));
                draw_image(path(thumb),pos+ImVec2(10*s,7*s),pos+ImVec2(83*s,80*s),256);
            }
            const auto buttons = failed ? 93*s : 62*s;
            const auto label = text(asset,"name").empty() ? job_title(job) : text(asset,"name");
            const auto info = category_label(snapshot,text(job,"category")) + "  ·  " + style_label(field(job,"style"));
            std::string state = job_state(status);
            if (validation) state = "품질 검사  ·  " + state;
            if (number(job,"count",1) > 1)
                state += std::format("   ·   시도 {}/{}",number(job,"attempt",1),number(job,"count"));
            const auto& stage = text(job,failed ? "error" : "stage");
            if (inspect) state += "   ·   " + score_label(version);
            else if (show_art && number(images.back(),"score",-1) >= 0)
                state += "   ·   이미지 " + score_label(images.back());
            if (!stage.empty() && stage != job_state(status)) state += "   ·   " + stage;
            clip_label(pos+ImVec2(x,5*s),{right-buttons,pos.y+31*s},label,ink);
            clip_label(pos+ImVec2(x,31*s),{right-5*s,pos.y+54*s},info,muted);
            clip_label(pos+ImVec2(x,54*s),{right-5*s,pos.y+80*s},state,status_color);
            ImGui::SetCursorScreenPos(pos);
            const bool result = inspect || show_art || (done && style);
            const auto hit = ImVec2(std::max(1.f,size.x-(done && result ? 0.f : buttons)),size.y);
            if (ImGui::InvisibleButton("##job",hit) && result) {
                if (style) {
                    data.style.local_preview = text(job,"preview");
                    data.tab = "styles";
                }
                else {
                    select(asset,version);
                    data.tab = "library";
                    data.inspect = true;
                    data.detail = show_art ? "art" : failed || validation ? "quality" : "model";
                    if (show_art) {
                        data.art_job = id;
                        data.art_image = text(images.back(),"image");
                    }
                    data.search.clear();
                    data.category.clear();
                    data.folder.clear();
                    data.favorites = false;
                }
            }
            record(prefix,label,result,"job");
            tip((label + "\n"+info+"\n"+state+"\n"+text(job,"prompt")).c_str());
            if (failed || status=="pending") {
                ImGui::SetCursorScreenPos({right-buttons,pos.y+5*s});
                if (failed) {
                    if (button(prefix+".retry","재시도",ready(),false,false,54*s))
                        send({{"action","retry"},{"job",id},{"start",false}});
                    tip(flag(job,"regenerate") ? "기존 후보를 보관하고 새 시드로 다시 생성하도록 대기합니다."
                        : "완료한 단계부터 이어가도록 대기합니다.");
                    ImGui::SameLine(0,3*s);
                } else ImGui::SetCursorScreenPos({right-37*s,pos.y+5*s});
                if (button(prefix+".remove","",ready(),false,false,30*s,Glyph::cross))
                    send({{"action","remove"},{"job",id}});
                tip("대기열에서 제외");
            } else if (result) {
                clip_label({right-buttons,pos.y+5*s},{right-4*s,pos.y+31*s},show_art ? "그림 보기" : "결과 보기",aqua);
            }
            ImGui::SetCursorScreenPos(pos);
            ImGui::Dummy(size);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}


void StyleDraft::load(const Json& style)
{
    id = text(style,"id");
    name = text(style,"name");
    version = number(style,"version",1);
    art = text(style,"art");
    proportions = text(style,"proportions");
    material = text(style,"material");
    palette = text(style,"palette");
    detail = text(style,"detail");
    description = text(style,"description");
    builtin = flag(style,"builtin");
    duplicate = false;
    modified = false;
    images.clear();
    for (const auto& image : list(style,"images")) {
        if (!image.is_string() || images.size()>=3) continue;
        const auto& file = image.get_ref<const std::string&>();
        if (!reference_path(file).empty()) images.push_back(file);
    }
}

Json StyleDraft::json() const
{
    return {{"id",id},{"name",name},{"version",version},{"art",art},{"proportions",proportions},
            {"material",material},{"palette",palette},{"detail",detail},{"description",description},
            {"images",images},{"builtin",builtin}};
}

void Frame::styles()
{
    if (list(snapshot,"styles").empty()) {
        wrap("프로젝트의 스타일 프리셋을 불러오는 중입니다.",muted);
        return;
    }
    const auto width = ImGui::GetContentRegionAvail().x;
    const bool split = width >= 740*s;
    const float left = split ? std::clamp(width*.51f,400*s,660*s) : 0;
    if (ImGui::BeginChild("##style_form",{left,0},ImGuiChildFlags_Borders)) {
        style_form();
        if (!split) style_preview();
    }
    ImGui::EndChild();
    if (split) {
        ImGui::SameLine();
        if (ImGui::BeginChild("##style_preview",{0,0},ImGuiChildFlags_Borders)) style_preview();
        ImGui::EndChild();
    }
}

void Frame::style_form()
{
    const auto& styles = list(snapshot,"styles");
    const auto& active = text(snapshot,"active_style");
    auto& draft = data.style;
    const auto width = ImGui::GetContentRegionAvail().x;
    const auto spacing = ImGui::GetStyle().ItemSpacing.x;
    const float half = std::max(40*s,(width-spacing)*.5f);
    Options options;
    for (const auto& style : styles) {
        auto name = style_label(style);
        if (text(style,"id") == active) name += "    ·    프로젝트 기본";
        if (!flag(style,"builtin")) name += "    ·    사용자";
        options.emplace_back(text(style,"id"),std::move(name));
    }
    strong(theme,"프로젝트 스타일");
    auto selected = draft.id;
    ImGui::BeginDisabled(draft.modified);
    if (combo("style.choose","스타일 프리셋",selected,options)) draft.load(by_id(styles,selected));
    ImGui::EndDisabled();
    if (draft.modified) tip("편집한 스타일을 저장하거나 되돌린 후 선택하세요.");
    const auto& source = by_id(styles,draft.id);
    const bool current = active == draft.id;
    if (draft.modified) {
        if (button("style.save",draft.duplicate ? "복사본 저장 · 적용" : "새 버전 저장 · 적용",
                   ready() && data.awaiting.is_null() && !trim(draft.name).empty(),true,false,half)) {
            data.requested = ImGui::GetTime();
            data.previous_count = styles.size();
            const auto style = draft.json();
            data.awaiting = {{"action","save_style"},{"style",style},{"id",draft.id},
                             {"version",draft.version},{"duplicate",draft.duplicate}};
            send({{"action","save_style"},{"style",style},{"duplicate",draft.duplicate},{"activate",true}});
        }
        ImGui::SameLine();
        if (button("style.undo","되돌리기",!pending,false,false,half)) draft.load(source);
    } else {
        if (button("style.select",current ? "프로젝트 기본" : "기본으로 적용",ready() && !current,true,false,half))
            send({{"action","select_style"},{"style_id",draft.id}});
        ImGui::SameLine();
        if (button("style.duplicate","복제 후 편집",true,false,false,half)) {
            draft.duplicate = true;
            draft.modified = true;
            draft.name += " 복사본";
        }
    }
    const bool readonly = draft.builtin && !draft.duplicate;
    if (readonly) wrap("기본 프리셋을 수정하려면 복제 후 편집하세요.",muted);
    else if (!draft.duplicate && draft.version != number(source,"version"))
        wrap("더 최근에 저장된 버전이 있습니다. 되돌리면 최신 버전을 불러옵니다.",amber);
    else wrap("저장한 설정은 앞으로 생성할 에셋에 적용됩니다. 기존 작업에는 이전 스타일이 유지됩니다.",muted);
    ImGui::SeparatorText("스타일 설정");
    ImGui::PushID(draft.id.c_str());
    ImGui::BeginDisabled(readonly);
    const auto field_row = [&](const char* key, const char* label, std::string& value, const char* example) {
        const std::string id = std::string("style.")+key;
        ImGui::AlignTextToFramePadding();
        tint(muted,label);
        if (width > 284*s) ImGui::SameLine(90*s);
        const bool presets = width > 345*s && !readonly && std::string_view(key) != "name";
        const auto remaining = ImGui::GetContentRegionAvail().x;
        draft.modified |= entry(id,label,value,example,1,presets ? remaining-78*s-spacing : -1);
        tip(value.c_str());
        if (presets) {
            ImGui::SameLine();
            std::string option;
            Options choices{{"","참고"}};
            for (const auto& style : styles) {
                if (flag(style,"builtin") && !text(style,key).empty())
                    choices.emplace_back(text(style,"id"),text(style,"name") + "  ·  " + text(style,key));
            }
            if (combo(id+".option",label,option,choices,78*s) && !option.empty()) {
                value = text(by_id(styles,option),key);
                draft.modified = true;
            }
            tip("기본 프리셋에서 이 항목만 가져옵니다.");
        }
    };
    field_row("name","이름",draft.name,"스타일 이름");
    field_row("art","화풍",draft.art,"예) 부드러운 수채화");
    field_row("proportions","신체 비율",draft.proportions,"인간형 캐릭터에만 적용");
    field_row("material","재질",draft.material,"예) 무광 도자기");
    field_row("palette","색상",draft.palette,"예) 크림색, 민트색과 군청색");
    field_row("detail","디테일",draft.detail,"예) 실루엣 중심의 단순한 형태");
    tint(muted,"추가 지침");
    draft.modified |= entry("style.description","추가 지침",draft.description,"",3);
    ImGui::EndDisabled();
    ImGui::PopID();
    ImGui::SeparatorText("스타일 참고 이미지");
    int remove = -1;
    if (!draft.images.empty() && ImGui::BeginTable("##style_images",3,ImGuiTableFlags_SizingStretchSame)) {
        for (std::size_t i=0; i<draft.images.size(); ++i) {
            ImGui::TableNextColumn();
            const auto id = "style.reference."+std::to_string(i);
            picture(id,draft.images[i],100*s,true);
            if (!readonly && button(id+".remove","제거",true,false,false,ImGui::GetContentRegionAvail().x))
                remove = static_cast<int>(i);
        }
        ImGui::EndTable();
    }
    if (remove >= 0) {
        draft.images.erase(draft.images.begin()+remove);
        draft.modified = true;
    }
    if (!readonly && draft.images.size()<3) {
        const auto label = std::format("이미지 추가    {}/3",draft.images.size());
        if (button("style.image",label.c_str(),true,false,false,width,Glyph::plus)) {
            if (const auto selected_image = choose_image(); !selected_image.empty()) {
                draft.images.push_back(selected_image);
                draft.modified = true;
            }
        }
    } else if (draft.images.empty()) {
        wrap("복사본에 화풍과 색감을 참고할 이미지를 최대 3장까지 추가할 수 있어요.",muted);
    }
}

void Frame::style_preview()
{
    auto& draft = data.style;
    const auto& categories = list(snapshot,"categories");
    ImGui::SeparatorText("스타일 미리보기");
    wrap("편집한 스타일을 저장하기 전에 원화 한 장을 만들어 볼 수 있어요.",muted);
    combo("style.category","테스트 카테고리",draft.category,choices(categories));
    entry("style.prompt","테스트 프롬프트",draft.prompt,"테스트할 모델의 모습을 입력하세요");
    wrap("미리보기를 만들면 프롬프트와 참고 이미지를 ChatGPT로 보냅니다.",muted);
    if (button("style.preview","미리보기 생성",ready() && !running() && !trim(draft.name).empty() &&
               !trim(draft.prompt).empty(),true,false,ImGui::GetContentRegionAvail().x,Glyph::sparkle)) {
        draft.local_preview.clear();
        send({{"action","preview_style"},{"prompt",trim(draft.prompt)},{"category",draft.category},
              {"style",draft.json()}});
    }
    const auto& source = draft.local_preview.empty() ? text(snapshot,"style_preview") : draft.local_preview;
    const auto& jobs = list(snapshot,"queue");
    Options images{{"","최근 결과"}};
    for (auto it = jobs.rbegin(); it != jobs.rend(); ++it)
        if (text(*it,"kind")=="style" && !text(*it,"preview").empty())
            images.emplace_back(text(*it,"preview"),style_label(field(*it,"style"))+"    ·    "+text(*it,"prompt"));
    if (!source.empty()) {
        if (images.size()>1) combo("style.history","스타일 테스트 기록",draft.local_preview,images);
        const auto image_height = std::clamp(ImGui::GetContentRegionAvail().y-27*s,190*s,590*s);
        picture("style.result",source,image_height);
        for (const auto& job : jobs) {
            if (text(job,"preview")==source) {
                wrap(style_label(field(job,"style")) + "  ·  " + text(job,"prompt"),muted);
                break;
            }
        }
    } else {
        gap(12*s);
        wrap("아직 테스트 결과가 없습니다.",muted);
    }
}
} // namespace maha::studio::asset_ui
