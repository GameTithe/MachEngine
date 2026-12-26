#include "apps/studio/asset_ui_internal.hpp"
#include "apps/studio/editor.hpp"
#include "apps/studio/model_preview.hpp"

#include <crtdbg.h>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace maha::studio;

void require(bool value, const std::string& message)
{
    if (!value) throw std::runtime_error(message);
}

Json library()
{
    Json style{{"id","toon"},{"name","Stylized Toon"},{"builtin",true},{"version",1},
               {"art","Crisp illustration"},{"detail","Medium"},{"images",Json::array()}};
    Json model{{"id","primary"},{"number",2},{"model","triangle.glb"},{"asset_id","primary-uuid"},
               {"score",97},{"status","approved"},{"best",true},{"eligible",true},{"category","character"},
               {"thumbnail","material.png"},{"concept","material.png"},{"prompt","A red fox"},{"style",style}};
    auto older = model;
    older.update({{"id","older"},{"number",1},{"asset_id","old-uuid"},{"score",81},{"best",false}});
    Json fox{{"id","fox"},{"name","붉은 여우"},{"tags",{"Mascot","nature"}},{"favorite",true},
             {"updated","2026-01-02"},{"category","character"},{"folder","forest/animals"},
             {"current","primary"},{"versions",{older,model}}};
    Json prop{{"id","stone"},{"name","Stone"},{"tags",{"Nature"}},{"category","prop"},
              {"updated","2026-01-01"},{"current","older"},{"versions",{older}}};
    return {{"revision",1},{"running",false},{"active_style","toon"},{"assets",{prop,fox}},
            {"styles",{style}},{"queue",Json::array()},{"categories",{
                {{"id","character"},{"label","인간형 캐릭터"}},{{"id","prop"},{"label","소품"}}}}};
}

struct TestUi {
    AssetUi ui;
    Theme theme;
    ModelPreview preview;
    Json snapshot = library();
    Json command;
    bool can_edit{true}, pending{}, legacy{};
    bool request_dialog{}, dialog_present{}, dismiss_dialog{};
    ImVec2 size{1280,900};
    fs::path project = fs::path(MAHA_SOURCE_ROOT) / "tests/fixtures/assets";

    TestUi()
    {
        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = size;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        theme.apply(1);
    }
    ~TestUi() { ImGui::DestroyContext(); }

    void draw()
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0,0});
        ImGui::SetNextWindowSize(size);
        ImGui::Begin("##ui_test",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
        if (legacy) ImGui::SmallButton("기존 작업창 · 툰 조명");
        if (request_dialog) {
            ImGui::OpenPopup("##editor_confirmation");
            request_dialog = false;
        }
        ui.draw(theme,nullptr,project,snapshot,can_edit,pending,[&](Json request) {
            require(command.is_null(),"duplicate submission");
            command = std::move(request);
        },preview);
        dialog_present = ImGui::IsPopupOpen("##editor_confirmation");
        if (ImGui::BeginPopupModal("##editor_confirmation")) {
            ImGui::TextUnformatted("Confirm exit");
            if (dismiss_dialog) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::End();
        ImGui::Render();
    }

    Json control(const std::string& id)
    {
        const auto controls = ui.state()["controls"];
        for (const auto& c : controls)
            if (c.at("id")=="asset_studio."+id) return c;
        return nullptr;
    }

    void click(const std::string& id, float horizontal = .5f)
    {
        command = nullptr;
        draw();
        const auto node = control(id);
        require(!node.is_null(),"control missing: " + id);
        const auto& bounds = node.at("bounds");
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(bounds[0].get<float>() + bounds[2].get<float>()*horizontal,
                            bounds[1].get<float>() + bounds[3].get<float>()*.5f);
        draw();
        io.AddMouseButtonEvent(0,true);
        draw();
        io.AddMouseButtonEvent(0,false);
        draw();
        draw();
    }

    void drag(const std::string& id, const std::string& expected)
    {
        const auto bounds = control(id).at("bounds");
        auto& io = ImGui::GetIO();
        const auto x = bounds[0].get<float>() + 30;
        const auto y = bounds[1].get<float>() + 30;
        io.AddMousePosEvent(x,y);
        draw();
        io.AddMouseButtonEvent(0,true);
        draw();
        io.AddMousePosEvent(x+36,y+14);
        draw();
        const auto* payload = ImGui::GetDragDropPayload();
        const bool matched = payload && payload->IsDataType(AssetUi::drag_type) &&
            payload->DataSize==static_cast<int>(expected.size()+1) &&
            std::string_view(static_cast<const char*>(payload->Data),expected.size())==expected;
        io.AddMouseButtonEvent(0,false);
        draw();
        require(matched,"drag source does not identify registered model");
    }

    void replace_text(const std::string& id, const char* input)
    {
        click(id);
        auto& io = ImGui::GetIO();
        for (bool down : {true, false}) {
            io.AddKeyEvent(ImGuiMod_Ctrl, down);
            io.AddKeyEvent(ImGuiKey_A, down);
            draw();
        }
        for (bool down : {true, false}) {
            io.AddKeyEvent(ImGuiKey_Backspace, down);
            draw();
        }
        if (*input) io.AddInputCharactersUTF8(input);
        draw();
    }
};

void browser(TestUi& app)
{
    auto& ui = app.ui;
    app.draw();
    require(ui.state()["asset"]=="fox","default newest sort");
    app.drag("asset.fox","primary-uuid");
    ui.apply({{"search","MAScot"},{"category","character"},{"favorites",true},{"folder","forest"}});
    app.draw();
    require(!app.control("asset.fox").is_null() && app.control("asset.stone").is_null(),"combined filtering");
    ui.apply({{"search","missing"}});
    app.click("reset_filters");
    require(!app.control("asset.stone").is_null(),"filter reset");
    app.click("asset.fox");
    app.click("detail.history");
    app.click("version.older");
    require(ui.state()["version"]=="older","select older version");
    app.click("activate");
    require(app.command["action"]=="activate" && app.command["version"]=="older","restore old version");
    app.click("place");
    require(app.command["op"]=="scene" && app.command["value"]["asset_id"]=="old-uuid","place old model");
    app.click("detail.info");
    app.click("favorite");
    require(app.command["action"]=="edit" && app.command["favorite"]==false,"favorite");
    app.click("detail.quality");
    app.click("review.visual");
    app.click("validate");
    require(app.command["action"]=="validate" && app.command["visual"]==false && app.command["repair"]==true,
            "manual local validation");
    app.click("detail.compare");
    require(!app.control("compare.before").is_null() && !app.control("compare.after").is_null(),"comparison");
    app.can_edit = false;
    app.click("place");
    require(app.command.is_null(),"blocked unsaved placement");
    app.can_edit = true;
    const auto before = ui.state();
    bool rejected = false;
    try { ui.apply({{"asset","stone"},{"sort","bad"}}); } catch (const std::exception&) { rejected = true; }
    require(rejected && ui.state()==before,"invalid navigation was not atomic");
}

void generation(TestUi& app)
{
    app.click("variation");
    app.click("form.bulk");
    app.click("form.visual");
    app.click("form.count",.91f);
    app.click("form.submit");
    auto& request = app.command;
    require(request["action"]=="enqueue" && request["start"]==false,"bulk enqueue");
    const auto item = request["items"].at(0);
    require(item["asset"]=="fox" && item["version"]=="older" && item["variation"]==true &&
            item["prompt"]=="A red fox" && item["visual"]==false && item["image"]=="material.png" && item["count"]==2,
            "variation reference and options");
    app.snapshot["error"] = "실패";
    app.draw();
    require(app.control("form.submit")["enabled"]==true,"discarded rejected draft");
    app.snapshot["error"] = "";
    app.click("form.submit");
    app.snapshot["queue"].push_back({{"id","first"},{"name","Fox"},{"status","pending"},{"visual",false}});
    app.snapshot["revision"] = 2u;
    app.draw();
    require(app.control("form.submit")["enabled"]==false,"did not clear accepted draft");
    app.click("queue.run");
    require(app.command["action"]=="run" && app.command.at("revision")==2u,"bulk run lost the displayed queue revision");
    app.snapshot["running"] = true;
    app.can_edit = false;
    app.click("queue.pause");
    require(app.command["action"]=="pause","pause");
    app.can_edit = true;
    app.snapshot["running"] = false;
    app.snapshot["queue"][0]["status"] = "failed";
    app.snapshot["queue"][0]["asset"] = "fox";
    app.snapshot["queue"][0]["version"] = "older";
    app.snapshot["revision"] = 3;
    app.click("job.first");
    const auto details = app.ui.state();
    require(details["tab"]=="library" && details["version"]=="older" && details["detail"]=="quality",
            "quality review must open the exact failed candidate");
    app.click("tab.queue");
    app.click("job.first.retry");
    require(app.command["action"]=="retry" && app.command["start"]==false,"retry silently ran");
    app.snapshot["queue"][0]["status"] = "pending";
    app.snapshot["revision"] = 4;
    app.click("job.first.remove");
    require(app.command["action"]=="remove" && app.command["job"]=="first","remove job");
    app.click("tab.library");
    app.click("regenerate");
    app.click("form.submit");
    require(app.command["start"]==true && app.command["items"][0]["asset"]=="fox" &&
            !app.command["items"][0].contains("version"),"regenerate in place");
    app.snapshot["queue"].push_back({{"id","second"},{"name","Fox"},{"status","done"},{"asset","fox"}});
    app.snapshot["revision"] = 5;
    app.draw();
    require(app.ui.state()["tab"]=="queue","individual submission did not follow progress");
}

void styles(TestUi& app)
{
    app.click("tab.styles");
    require(app.control("style.name").at("enabled")==false,"built-in preset appears editable");
    app.click("style.duplicate");
    app.click("style.save");
    require(app.command["action"]=="save_style" && app.command["activate"]==true &&
            app.command["duplicate"]==true && app.command["style"]["art"]=="Crisp illustration","duplicate");
    auto style = app.command["style"];
    style.update({{"id","custom-style"},{"builtin",false}});
    app.snapshot["styles"].push_back(style);
    app.snapshot["active_style"] = "custom-style";
    app.draw();
    require(app.ui.state()["style_id"]=="custom-style","new style not selected");
    app.click("style.prompt");
    ImGui::GetIO().AddInputCharactersUTF8("수채화 여우");
    app.draw();
    app.click("style.preview");
    require(app.command["action"]=="preview_style" && app.command["prompt"]=="수채화 여우","preview user style");
    app.size = {480,188};
    app.legacy = true;
    app.click("tab.generate");
    require(app.ui.state()["expanded"]==true,"small generation panel did not expand");
    app.click("expand");
    require(app.ui.state()["expanded"]==false && app.ui.state()["tab"]=="library",
            "small panel did not return to the library");
    app.project /= "other";
    app.draw();
    require(app.ui.state()["tab"]=="library" && app.ui.state()["asset"]=="","selection leaked into another project");
}

void boundaries(TestUi& app)
{
    app.size = {785,165};
    app.ui.apply({{"tab","library"},{"asset","fox"},{"detail","info"},{"expanded",false}});
    app.draw();
    const auto bounds = app.control("asset.fox").at("bounds");
    require(bounds[1].get<float>()+bounds[3].get<float>() <= app.size.y,"short dock clipped asset");
    require(app.control("back").is_null(),"short dock showed clipped inspector");
    app.click("asset.fox");
    require(app.ui.state()["expanded"]==true,"short dock did not expand the selected model");
    app.click("expand");
    require(!app.control("asset.fox").is_null(),"expanded inspector covered short dock after closing");
    app.size = {1280,900};
    app.legacy = false;
    app.snapshot = library();
    app.snapshot["assets"][1]["versions"][1].update({{"critical",true},{"concept","../outside.png"}});
    app.ui.reset();
    app.draw();
    require(app.control("place").at("enabled")==false,"critical model exposed as placeable");
    app.click("variation");
    require(app.ui.state()["tab"]=="library","untrusted project image reached a generation form");
}

void metadata_edits(TestUi& app)
{
    app.ui.reset();
    app.snapshot = library();
    app.snapshot["revision"] = 10u;
    auto& fox = app.snapshot["assets"][1];
    app.ui.apply({{"asset","fox"},{"detail","info"}});
    app.replace_text("tags","local, blue");
    fox["name"] = "Renamed by MCP";
    fox["folder"] = "shared";
    app.snapshot["revision"] = 11u;
    app.click("favorite");
    require(app.command == Json{{"op","asset_studio"},{"action","edit"},{"asset","fox"},{"revision",11u},
                                {"favorite",false}},"favorite overwrote unrelated metadata");
    fox["favorite"] = false;
    app.snapshot["revision"] = 12u;
    app.click("save");
    require(app.command == Json{{"op","asset_studio"},{"action","edit"},{"asset","fox"},{"revision",12u},
                                {"tags",{"local","blue"}}},"remote fields leaked into local patch");
    fox["tags"] = {"local","blue"};
    app.snapshot["revision"] = 13u;
    app.draw();
    require(!app.control("save").at("enabled").get<bool>(),"saved tags still marked dirty");

    app.replace_text("name","Local name");
    app.replace_text("edit_folder","local/fox");
    fox["name"] = "MCP name";
    app.snapshot["revision"] = 14u;
    app.draw();
    require(app.control("save").at("enabled")==false && !app.control("edit.latest").is_null(),
            "same-field change was silently overwritten");
    app.ui.apply({{"asset","stone"}});
    app.draw();
    app.ui.apply({{"asset","fox"}});
    app.click("edit.latest");
    app.click("save");
    require(app.command.at("folder")=="local/fox" && !app.command.contains("name"),
            "conflict resolution discarded independent changes");
    fox["folder"] = "local/fox";
    app.snapshot["revision"] = 15u;
    app.draw();
    app.replace_text("name","Keep my name");
    fox["name"] = "Another change";
    app.snapshot["revision"] = 16u;
    app.click("edit.keep");
    app.click("save");
    require(app.command.at("name")=="Keep my name" && app.command.at("revision")==16u,
            "local conflict resolution lost the user's text");
}

void version_actions(TestUi& app)
{
    app.ui.reset();
    app.snapshot = library();
    auto& older = app.snapshot["assets"][1]["versions"][0];
    older.update({{"asset_id",""},{"stale",true}});
    app.ui.apply({{"asset","fox"},{"version","older"},{"detail","info"}});
    app.click("activate");
    require(app.command.at("version")=="older" && app.control("place").at("enabled")==false,
            "detached verified version cannot be registered again");
    older["asset_id"] = "stale-uuid";
    app.draw();
    require(app.control("activate").at("enabled")==false,"stale binding reactivated");
    older.update({{"asset_id",""},{"critical",true}});
    app.draw();
    require(app.control("activate").at("enabled")==false,"critical detached version reactivated");
    older.update({{"critical",false},{"eligible",false}});
    app.draw();
    require(app.control("activate").at("enabled")==false,"failed candidate reactivated");

    app.snapshot["queue"].push_back({{"id","review"},{"kind","validate"},{"status","done"},
                                      {"asset","fox"},{"version","older"}});
    app.ui.apply({{"tab","queue"}});
    app.click("job.review");
    require(app.ui.state()["version"]=="older" && app.ui.state()["detail"]=="quality",
            "completed validation did not open its report");
    app.click("variation");
    app.replace_text("form.prompt","");
    app.click("form.submit");
    const auto& item = app.command.at("items").at(0);
    require(item.at("prompt")=="" && item.at("version")=="older" && item.at("image")=="material.png",
            "image-only variation restored a removed prompt");
}

void generated_art(TestUi& app)
{
    app.ui.reset();
    app.snapshot = library();
    app.snapshot["assets"].push_back({{"id","knife"},{"name","기본칼"},{"category","weapon"},
                                      {"current",""},{"versions",Json::array()}});
    auto& queue = app.snapshot["queue"];
    queue.push_back({{"id","blade"},{"asset","knife"},{"status","pending"},{"kind","generate"},
                     {"stage","대기"},{"artifacts",Json::array()}});
    app.ui.apply({{"tab","library"},{"asset","knife"}});
    app.draw();
    require(app.ui.state()["detail"]=="art" && app.ui.state()["displayed_art"]=="" &&
            !app.control("art.queue").is_null() && app.control("art.retry").is_null(),"pending generation");
    auto& job = queue[0];
    job.update({{"status","running"},{"stage","원화 검사"}});
    auto& images = job["artifacts"];
    images.push_back({{"stage","concept"},{"image","material.png"},{"score",-1},{"eligible",false}});
    app.snapshot["revision"] = 2;
    app.draw();
    require(app.ui.state()["displayed_art"]=="material.png" && app.control("art.image").at("enabled")==true,
            "in-progress artwork hidden");
    images[0]["score"] = 84;
    images.push_back({{"stage","concept"},{"image","material-alternate.png"},{"score",83},{"eligible",false}});
    job.update({{"status","failed"},{"error","발광 효과"}});
    app.snapshot["revision"] = 3;
    app.draw();
    require(app.ui.state()["displayed_art"]=="material-alternate.png" &&
            app.ui.state(false)["displayed_art"]=="" && app.control("place").is_null() &&
            app.control("activate").is_null(),"failed review should show the last image without publishing");
    app.click("art.previous");
    require(app.ui.state()["displayed_art"]=="material.png","previous rejected image unavailable");
    app.click("art.latest");
    require(app.ui.state()["displayed_art"]=="material-alternate.png","latest image unavailable");
    app.click("art.retry");
    require(app.command.at("action")=="retry" && app.command.at("job")=="blade" &&
            app.command.at("start")==false,"retry must only enqueue");
    app.ui.apply({{"asset","knife"},{"detail","art"},{"art_image","../outside.png"}});
    app.draw();
    require(app.ui.state()["displayed_art"]=="material-alternate.png","displayed non-artifact path");
    auto newer = job;
    newer.update({{"id","later"},{"status","pending"},{"stage","대기"},{"artifacts",Json::array()}});
    queue.push_back(newer);
    app.snapshot["revision"]=4;
    app.draw();
    require(app.control("art.retry").is_null() && app.ui.state()["displayed_art"]=="material-alternate.png",
            "queued retry lost the previous artwork or used its status");
    queue[1] = queue[0];
    queue[1]["id"]="later";
    app.snapshot["revision"]=5;
    app.draw();
    app.click("art.retry");
    require(app.command.at("job")=="later","latest retry selected wrong job");
    app.click("art.previous");
    app.click("art.previous");
    app.click("art.retry");
    require(app.command.at("job")=="blade","shared input image retried an unrelated job");
    queue[1]["artifacts"][1]["generated_at"]="2026-12-26T02:00:00.001+00:00";
    queue[0]["artifacts"].push_back({{"image","material.png"},{"stage","concept"},{"score",86},
                                      {"generated_at","2026-12-26T02:00:00.002+00:00"}});
    app.snapshot["revision"]=51;
    app.draw();
    app.click("art.latest");
    require(app.ui.state()["displayed_art"]=="material.png","new retry hidden by older queue entry");
    app.click("art.retry");
    require(app.command.at("job")=="blade","reordered artwork lost retry owner");
    app.click("art.previous");
    require(app.ui.state()["displayed_art"]=="material-alternate.png","earlier bulk artwork hidden");
    queue[0]["artifacts"].erase(2);
    queue[0]["asset"]="fox";
    app.snapshot["revision"]=6;
    app.ui.apply({{"asset","fox"},{"detail","model"}});
    app.draw();
    require(app.ui.state()["displayed_art"]=="" && app.control("place").at("enabled")==true,
            "failed regeneration replaced existing model");
    app.click("detail.art");
    require(app.ui.state()["displayed_art"]=="material-alternate.png","existing model hides rejected art");
    app.click("detail.model");
    require(app.ui.state()["version"]=="primary" && app.control("place").at("enabled")==true,
            "model selection lost after viewing rejected art");
}

void pending_disclosure()
{
    asset_ui::QueueIndex jobs;
    Json snapshot = {{"revision",1},{"queue",Json::array({
        {{"status","pending"},{"kind","validate"},{"visual",false}},
        {{"status","pending"},{"kind","generate"},{"visual",true},{"publish_retry",true}},
        {{"status","done"},{"kind","generate"},{"visual",true}}
    })}};
    jobs.update(snapshot);
    require(!jobs.generates && !jobs.review,"local audits and import retries must not imply account usage");
    snapshot["queue"][0]["visual"] = true;
    snapshot["revision"] = 2;
    jobs.update(snapshot);
    require(!jobs.generates && jobs.review,"audit only sends review material");
    snapshot["queue"][1]["publish_retry"] = false;
    snapshot["revision"] = 3;
    jobs.update(snapshot);
    require(jobs.generates && jobs.review,"mixed waiting requests need both disclosures");
    snapshot["queue"] = Json::array({{{"status","pending"},{"kind","style"},{"visual",true}}});
    snapshot["revision"] = 4;
    jobs.update(snapshot);
    require(jobs.generates && !jobs.review,"style test only generates an image");
}

void refresh_and_dialog(TestUi& app)
{
    app.ui.reset();
    app.snapshot = library();
    app.snapshot["running"] = true;
    app.can_edit = false;
    app.pending = true;
    app.click("sync");
    require(app.command.is_null(),"sync bypassed an outstanding request");
    app.pending = false;
    app.click("sync");
    require(app.command.at("action")=="sync","running worker prevented status refresh");
    app.click("sync");
    require(app.command.is_null(),"rapid refresh launched another worker");
    app.can_edit = true;
    app.ui.apply({{"expanded",true}});
    app.draw();
    app.request_dialog = true;
    app.draw();
    app.draw();
    require(app.dialog_present,"asset popup replaced the editor's close confirmation");
    app.dismiss_dialog = true;
    app.draw();
}
} // namespace

int main()
{
#ifdef _DEBUG
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    try {
        TestUi app;
        browser(app);
        generation(app);
        styles(app);
        boundaries(app);
        metadata_edits(app);
        version_actions(app);
        generated_art(app);
        pending_disclosure();
        refresh_and_dialog(app);
        std::cout << "Asset library, version, placement, validation, generation, queue, style and layout checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
