#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "editor.hpp"
#include "creation.hpp"
#include "game_project.hpp"
#include "engine/assets/vfx_catalog.hpp"

#include "engine/commands/launch.hpp"
#include "engine/modules/parameters.hpp"
#include "engine/commands/assetdb.hpp"
#include "engine/commands/combat_script.hpp"
#include "engine/commands/project.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <format>
#include <fstream>
#include <mutex>
#include <string_view>

namespace maha::studio {
using modules::ValidationError;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
[[noreturn]] void reject(std::string code, std::string reason)
{
    throw ValidationError(std::move(code), "", std::move(reason));
}

void require(bool ok)
{
    if (!ok) reject("E_ARGUMENT", "Invalid Studio command or arguments");
}

std::string error_code(const std::exception& e)
{
    if (const auto* v = dynamic_cast<const ValidationError*>(&e)) return v->code;
    if (dynamic_cast<const Json::exception*>(&e)) return "E_ARGUMENT";
    if (dynamic_cast<const fs::filesystem_error*>(&e)) return "E_IO";
    return "E_STUDIO";
}

std::string describe(const std::exception& e)
{
    const auto code = error_code(e);
    if (code == "E_JSON" || code == "E_DUPLICATE_KEY" || code == "E_SCHEMA")
        return "프로젝트 파일의 JSON 형식이 올바르지 않습니다. 원본과 백업을 확인하세요.";
    if (code == "E_SCHEMA_VERSION" || code == "E_PROJECT_SECTION")
        return "프로젝트 또는 모듈 데이터의 형식과 버전을 확인하세요.";
    if (code == "E_JOURNAL")
        return "저장 기록을 확인할 수 없습니다. .maha를 포함한 폴더 전체를 보존하고 복구 기록을 확인하세요.";
    if (code == "E_FILE_WRITE")
        return "파일을 저장하지 못했습니다. 경로 길이, 쓰기 권한과 다른 프로그램의 파일 사용 여부를 확인하세요.";
    if (code == "E_PROCESS")
        return "외부 도구 실행에 실패했습니다. 프로젝트의 .maha/runtime 폴더에서 최근 빌드 로그를 확인하세요.";
    if (dynamic_cast<const Json::exception*>(&e)) return "명령이나 프로젝트 데이터의 형식이 올바르지 않습니다.";
    if (dynamic_cast<const fs::filesystem_error*>(&e)) return "프로젝트 파일에 접근할 수 없습니다.";
    std::string message(e.what());
    if (message.find(":\\") != std::string::npos || message.find(":/") != std::string::npos)
        return "프로젝트 경로와 파일 권한을 확인하세요.";
    if (message.starts_with(": ")) message.erase(0,2);
    return message;
}

Document open_project(fs::path path, const modules::Catalog& catalog)
{
    path = path.lexically_normal();
    if (!path.has_filename() && path.has_relative_path()) path = path.parent_path();
    if (path.filename() == "project.maha.json" && fs::is_regular_file(path)) path = path.parent_path();
    if (!fs::is_regular_file(path / "project.maha.json"))
        reject("E_PROJECT", "프로젝트 폴더에서 project.maha.json을 찾지 못했습니다.");
    auto document = Document::load(path, catalog);
    const auto& actors = document.current.project.at("settings").at("combat").at("actors");
    if (!actors.empty()) document.current.selected = actors.front().at("id").get<std::string>();
    return document;
}

Json command_list()
{
    Json list = Json::array();
    for (const auto& [op, detail] : std::initializer_list<std::pair<const char*, const char*>>{
        {"select", "Select entity UUID or null"}, {"focus", "Frame an entity UUID in the Scene view"},
        {"scene", "Edit an entity field. translation/scale XYZ, rotation XYZW, color RGBA, name, parent UUID or null, delete true. create takes XYZ. create_asset takes {asset_id,translation}. duplicate copies a visual mesh. loadout on the player takes {model,weapon} asset IDs, null retains that slot."},
        {"asset_studio", "Navigate the character panel, preview a model, sync, edit, enqueue, run, pause, remove, retry, validate, activate, save_style, select_style or preview_style. Read asset_library for state, queue and versions."},
        {"gameplay", "Replace player gameplay Luau with expected_sha256 and source (null resets). Optional loadout is null or {entity,model,weapon}."},
        {"compose", "Create models, motion, effects and optional player Luau in one verified edit. See studio_compose. Null retains each slot. Query job with request_id."},
        {"script", "Validate and replace the active combat Luau source on a clean stopped project. Supply expected_sha256 and source or null to reset."},
        {"asset_settings", "Show or hide import settings by asset_id and visible"},
        {"asset_reimport", "Reimport asset_id with expected_key. Optional project-relative source and variants, style and target"},
        {"prefab", "Create, instantiate, reapply, detach or revert by entity UUID. Use apply_override or revert with a field in value"},
        {"toon_settings", "Edit a validated Toon lighting setting as an undoable draft change"},
        {"create_project", "Create in this workspace with name, action preset, windows-x64 target, fields and request_id UUID. Optional git and wiki booleans. Wiki uses a project-local directory with sharing off."},
        {"open_project", "Open an absolute project folder or project.maha.json path on a clean stopped editor"},
        {"project_section", "Replace a registered project section with module and data object"},
        {"game_setting", "Edit one declared native game setting by key and typed value. See settings.project_sections['studio.game'].data.fields"},
        {"export_game", "Export the clean, trusted native project to a standalone Windows folder and ZIP. Query job for paths"},
        {"cancel_job", "Cancel by id before publishing a project or switching Game sessions"},
        {"profile", "Set preset or fields from parameters. Legacy damage and movement_speed are accepted"},
        {"tool", "Choose select, move, rotate or scale"}, {"panel", "Set panel by id and visible boolean"},
        {"grid", "Set enabled boolean"}, {"snap", "Set enabled boolean"},
        {"camera", "Set editor camera value with target XYZ, yaw_deg, pitch_deg, distance_m"},
        {"reset_view", "Reset the editor camera"}, {"undo", "Undo one draft edit or saved transaction"},
        {"redo", "Redo one draft edit or saved transaction"}, {"save", "Verify and commit the draft"},
        {"play", "Save draft and play in an isolated DX12 Player"}, {"pause", "Pause in the game tab"},
        {"resume", "Resume the game"}, {"step", "Advance one paused tick"}, {"stop", "Discard PlayWorld"},
        {"quick_save", "Save a checkpoint for this project"}, {"quick_load", "Restore the checkpoint in a new Player"},
        {"build", "Build and verify the current configuration"}, {"refresh", "Read the saved project when clean"}})
        list.push_back({{"op", op}, {"description", detail}});
    return {{"commands", list}, {"guards", {"expected_context", "expected_revision"}},
            {"queries", {"state", "commands", "job", "screenshot", "asset_library", "wiki"}}};
}

void validate_shape(const Json& command)
{
    require(command.is_object() && command.contains("op"));
    const auto op = command.at("op").get<std::string>();
    auto exact = [&](std::initializer_list<const char*> fields) {
        require(command.size() == fields.size() + 1 &&
                std::ranges::all_of(fields, [&](auto key) { return command.contains(key); }));
    };
    if (op == "create_project") {
        require(command.size() == 6 + command.contains("git") + command.contains("wiki") &&
                (!command.contains("git") || command.at("git").is_boolean()) &&
                (!command.contains("wiki") || command.at("wiki").is_boolean()));
        const auto& id = command.at("request_id").get_ref<const std::string&>();
        const auto parsed = kernel::Uuid::parse(id);
        require(parsed && parsed->str() == id && command.at("fields").is_object() &&
                command.at("name").is_string() && command.at("preset").is_string() && command.at("target").is_string());
    } else if (op == "open_project") {
        exact({"path"});
        const auto& path = command.at("path").get_ref<const std::string&>();
        require(path.find('\0') == std::string::npos && fs::u8path(path).is_absolute());
    } else if (op == "game_setting") {
        exact({"key","value"});
        require(command.at("key").is_string());
    } else if (op == "project_section") {
        exact({"module","data"});
        require(command.at("module").is_string() && command.at("data").is_object());
    } else if (op == "cancel_job") {
        exact({"id"});
        require(command.at("id").is_string());
    } else if (op == "profile") {
        if (command.contains("fields")) {
            const auto& values = command.at("fields");
            require(values.is_object() && !values.empty() && !command.contains("damage") && !command.contains("movement_speed"));
        }
        const auto fields = command.contains("preset") + command.contains("damage") + command.contains("movement_speed") +
                            command.contains("fields");
        require(fields && command.size() == 1u + fields);
    } else if (op == "compose") {
        exact({"entity","source","avatar","weapon","motion","props","effects","allow_art","request_id","expected_sha256"});
        const auto id = command.at("request_id").get<std::string>();
        const auto parsed = kernel::Uuid::parse(id);
        require(parsed && parsed->str() == id && command.at("allow_art").is_boolean() &&
                command.at("entity").is_string() && command.at("expected_sha256").is_string() &&
                command.at("props").is_array() && command.at("props").size() <= 4 &&
                command.at("effects").is_array() && command.at("effects").size() <= 5);
    } else if (op == "gameplay") {
        if (command.contains("loadout")) {
            exact({"expected_sha256","source","loadout"});
            const auto& slots = command.at("loadout");
            if (!slots.is_null()) require(slots.is_object() && slots.size() == 3 && slots.contains("model") &&
                slots.contains("weapon") && slots.contains("entity") && slots.at("entity").is_string());
        } else exact({"expected_sha256","source"});
    } else if (op == "script") {
        exact({"expected_sha256","source"});
    } else if (op == "asset_settings") {
        exact({"asset_id","visible"});
        require(command.at("visible").is_boolean());
    } else if (op == "asset_studio") {
        AssetClient::validate(command);
    } else if (op == "asset_reimport") {
        require(command.at("asset_id").is_string() && command.at("expected_key").is_string());
        for (const auto& [key, value] : command.items()) {
            if (key == "op" || key == "asset_id" || key == "expected_key") continue;
            if (key == "variants" && value.is_null()) continue;
            require((key == "source" || key == "variants" || key == "style" || key == "target")
                && value.is_string() && value != "");
        }
    } else if (op == "prefab") {
        const std::string action = command.at("action");
        require(action == "create" || action == "instantiate" || action == "reapply" || action == "revert" ||
                action == "apply_override" || action == "detach");
        if (command.contains("value")) exact({"entity", "action", "value"});
        else exact({"entity", "action"});
    } else if (op == "scene") {
        const auto field = command.at("field").get<std::string>();
        require(field == "create" || field == "create_asset" || field == "loadout" || field == "duplicate" || field == "parent" || field == "translation" ||
                field == "rotation" || field == "scale" || field == "name" || field == "delete" || field == "color" || field == "asset_id");
        if (field == "create" || field == "create_asset") exact({"field", "value"});
        else if (field == "duplicate") exact({"field", "entity"});
        else exact({"entity", "field", "value"});
    } else if (op == "toon_settings") exact({"field", "value"});
    else if (op == "select" || op == "focus") exact({"entity"});
    else if (op == "panel") exact({"visible", "panel"});
    else if (op == "tool") exact({"tool"});
    else if (op == "grid" || op == "snap") exact({"enabled"});
    else if (op == "camera") exact({"value"});
    else exact({});
}
}

// Once the writer has won the race, a late cancel must never report a committed change as discarded.
struct Editor::WorkControl {
    enum Phase { preparing, cancelled, publishing };
    std::atomic<Phase> phase{preparing};
    std::atomic<commands::BuildStep> step{commands::BuildStep::configure};
    std::stop_source stop;
    std::mutex progress_lock;
    std::string production;
    bool cancel()
    {
        auto expected = preparing;
        if (!phase.compare_exchange_strong(expected, cancelled)) return false;
        stop.request_stop();
        return true;
    }
    void advance(commands::BuildStep next)
    {
        auto expected = preparing;
        if (phase == cancelled || (next == commands::BuildStep::publish && !phase.compare_exchange_strong(expected, publishing)))
            reject("E_CANCELLED", "작업을 취소했습니다.");
        step = next;
    }
};

// Only the UI thread may create or switch a Game window. The journal writer waits here
// until the hidden candidate has re-exported its checkpoint and completed a DX12 frame.
struct Editor::ReloadGate {
    struct Candidate { Json project, lock, receipt; };
    std::promise<Candidate> prepared;
    std::future<Candidate> pending{prepared.get_future()};
    std::promise<void> permission;
    bool released{};
    void release(const std::string& error = {})
    {
        if (released) return;
        if (error.empty()) permission.set_value();
        else permission.set_exception(std::make_exception_ptr(ValidationError("E_RELOAD", "", error)));
        released = true;
    }
    void verify(const Json& project, const Json& lock, const Json& receipt)
    {
        auto wait = permission.get_future();
        prepared.set_value({project, lock, receipt});
        if (wait.wait_for(45s) != std::future_status::ready) reject("E_RELOAD", "Timed out restoring the Game");
        wait.get();
    }
};

bool Editor::valid_model_id(std::string_view id)
{
    auto alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && id.size() <= 96 && alnum(id.front()) &&
        std::ranges::all_of(id, [=](char c) { return alnum(c) || c == '-' || c == '_' || c == '.'; });
}

void Editor::save_model()
{
    if (!valid_model()) return;
    std::error_code ec;
    fs::create_directories(assistant_model_path_.parent_path(),ec);
    std::ofstream out(assistant_model_path_);
    out << assistant_model_ << '\n' << assistant_effort_;
    out.close();
    model_save_failed_ = !out;
}

Editor::Editor(void* window, fs::path workspace, fs::path project, std::string pipe, Theme& theme,
    render::Dx12Renderer& renderer, Compositor& compositor, modules::Catalog catalog, fs::path model_path,
    Attachment (*read_image)())
    : window_(window), workspace_(std::move(workspace)), pipe_id_(std::move(pipe)), theme_(theme),
      renderer_(renderer), compositor_(compositor), catalog_(std::move(catalog)),
      bridge_(pipe_id_), context_id_(kernel::Uuid::generate().str()), assistant_model_path_(std::move(model_path))
{
    load_models();
    paste_.read = read_image;
    std::ifstream model_file(assistant_model_path_);
    char stored[97]{};
    if (model_file.getline(stored, sizeof(stored))) {
        assistant_model_ = stored;
        if (!valid_model()) assistant_model_.clear();
        else if (model_file.getline(stored, sizeof(stored)) && supports_effort(stored)) assistant_effort_ = stored;
    }
    document_.saved = commands::inspect_project({}, catalog_);
    scan_projects();
    job_ = {{"status", "idle"}};
    runtime_ = play_.state();
    controls_ = Json::array();
    if (!project.empty()) {
        try {
            install(open_project(project, catalog_));
            wiki_installed("open");
            log("장면을 열었습니다.  " + document_.saved.at("name").get<std::string>());
        } catch (const std::exception& e) {
            open_path_ = utf8(project);
            fail(e);
        }
    }
}

void Editor::configure_native_session(bool hidden, bool trusted)
{
    hidden_ = hidden;
    trust_native_ = trusted && !document_.root.empty() && native_game();
}

commands::NativeAccess Editor::native_access() const
{
    const auto stats = renderer_.stats();
    return {trust_native_, hidden_, stats.software_adapter, stats.debug_layer};
}

Editor::~Editor()
{
    ask_stop_.request_stop();
    if (gate_) gate_->release("Studio closing");
    play_.stop();
    if (character_process_) CloseHandle(static_cast<HANDLE>(character_process_));
    if (vfx_process_) CloseHandle(static_cast<HANDLE>(vfx_process_));
}

void Editor::scan_projects()
{
    projects_.clear();
    std::error_code ec;
    for (fs::directory_iterator it(workspace_, ec); it != fs::directory_iterator{}; it.increment(ec)) {
        const auto& entry = *it;
        if (entry.path().filename().native().starts_with(L".maha-create-")) continue;
        if (entry.is_directory(ec) && fs::is_regular_file(entry.path() / "project.maha.json", ec))
            projects_.push_back(entry.path());
    }
    std::ranges::sort(projects_);
}

std::wstring Editor::title() const
{
    if (document_.root.empty()) return L"MachStudio  —  프로젝트 선택";
    return (unsaved() ? L"* " : L"") + document_.root.filename().native() + L"  —  MachStudio";
}

std::string Editor::context() const { return context_id_ + "-" + std::to_string(serial_); }

Panel& Editor::panel(std::string_view id)
{
    for (auto& p : panels_) if (id == p.id) return p;
    reject("E_ARGUMENT", "Unknown panel");
}

bool Editor::can_configure() const
{
    return can_edit() || (!busy() && !closing_ && play_.active() && !play_.reloading() && !play_.persisting() &&
        (last_mode_ == "paused" || last_mode_ == "playing") && runtime_.at("tick") != 0);
}

void Editor::sync_settings()
{
    parameters_ = modules::module_parameters(catalog_, draft().project, draft().activation_order);
    field_edits_.clear();
}

void Editor::log(std::string message, std::string code)
{
    auto stamp = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    events_.push_back({{"time", std::format("{:%T}", stamp)}, {"code", code}, {"message", std::move(message)}});
    if (events_.size() > 80) events_.erase(events_.begin());
}

void Editor::fail(const std::exception& e)
{
    if (document_.root.empty()) open_error_ = describe(e);
    else sync_settings();
    log(describe(e), error_code(e));
    viewport_.cancel_preview();
    editing_id_.clear();
    drag_id_.clear();
    modifying_ = false;
}

void Editor::load_view(const Document& doc, const Draft& next)
{
    const auto style = next.project.at("bindings").at("render.style").get<std::string>();
    if (style != style_ || doc.root != document_.root) {
        Viewport candidate;
        candidate.load(doc.root, doc.inspect(next));
        if (!style_.empty() && doc.root == document_.root) candidate.set_camera(viewport_.state().at("camera"));
        candidate.grid = viewport_.grid;
        candidate.snap = viewport_.snap;
        if (style != style_) {
            const auto result = renderer_.install_style_pipeline(render::scene_render_graph(), candidate.shaders());
            if (!result) reject(result.error().code, result.error().message);
        }
        viewport_ = std::move(candidate);
        style_ = style;
    } else {
        viewport_.load(doc.root, doc.inspect(next));
    }
    editing_id_.clear();
    drag_id_.clear();
    modifying_ = false;
}

void Editor::install(Document next)
{
    next.saved["gameplay"] = commands::gameplay_script(next.current.project);
    auto script = next.saved.at(gameplay_tab_ ? "gameplay" : "script").at("source").get<std::string>();
    auto parameters = modules::module_parameters(catalog_, next.current.project, next.current.activation_order);
    const bool dirty = next.dirty();
    load_view(next, next.current);
    if (document_.root != next.root || document_.saved.at("project_id") != next.saved.at("project_id")) {
        trust_native_ = open_trust_ = false;
        native_pending_ = last_export_ = nullptr;
        asset_client_.reset(next.root, next.saved.at("project_id").get<std::string>());
        asset_ui_.reset();
        advanced_assets_ = sync_assets_ = false;
        if (vfx_process_) CloseHandle(static_cast<HANDLE>(vfx_process_));
        vfx_process_ = nullptr;
        vfx_status_.clear();
        filter_.clear();
        module_filter_.clear();
        prompt_.clear();
        asset_id_.clear();
        last_prompt_.clear();
        paste_.image.reset();
        paste_.error.clear();
        last_image_.reset();
        assistant_result_job_.clear();
        assistant_script_job_.clear();
        answer_.clear();
        provider_ = nullptr;
        assistant_error_.clear();
        allow_art_ = false;
    } else if (document_.saved.at("assets") != next.saved.at("assets")) {
        asset_client_.invalidate();
    }
    document_ = std::move(next);
    native_script_key_.clear();
    panel("script").title = native_game() ? "게임 코드###script" : "Luau###script";
    panel("script").label = native_game() ? "게임 코드" : "Luau";
    asset_client_.reconcile(document_.saved.at("assets"));
    asset_options_ = nullptr;
    dirty_ = dirty;
    script_text_ = std::move(script);
    script_changed_ = false;
    parameters_ = std::move(parameters);
    field_edits_.clear();
    open_error_.clear();
    touch();
}

void Editor::begin_job(const std::string& id, const std::string& op, const char* detail)
{
    if (job_.contains("id")) {
        job_["cancellable"] = false;
        recent_jobs_.push_front(std::move(job_));
        if (recent_jobs_.size() > 63) recent_jobs_.pop_back();
    }
    started_ = Clock::now();
    job_ = {{"id", id}, {"op", op}, {"status", "running"}, {"detail", detail},
            {"project", document_.saved.value("name", "")}, {"base_revision", revision()}};
}

bool Editor::cancellable() const
{
    return work_control_ && work_control_->phase == WorkControl::preparing;
}

Json Editor::find_job(const std::string& id) const
{
    if (job_.contains("id") && job_.at("id") == id) {
        auto result = job_;
        result["cancellable"] = cancellable();
        if (busy()) result["elapsed_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started_).count();
        return result;
    }
    for (const auto& job : recent_jobs_) if (job.at("id") == id) return job;
    return nullptr;
}

void Editor::start_work(std::string op, const fs::path& path, const std::string& preset, Json arguments, std::string id,
                        const WikiOptions* options)
{
    if (busy()) reject("E_BUSY", "A project operation is in progress");
    if (id.empty()) id = kernel::Uuid::generate().str();
    Document doc{document_.root, document_.base, document_.migrated_base, document_.saved, document_.current};
    auto control = op == "asset_reimport" || op == "open" || op == "refresh" ? nullptr : std::make_shared<WorkControl>();
    if (op == "compose") control->production = "제작 계획 확인 중";
    if (op == "reload") gate_ = std::make_shared<ReloadGate>();
    play_after_job_ = op == "play";
    if (play_after_job_) {
        auto& scene = panel("scene");
        scene.open = true;
        focus_panel_ = scene.id;
    }
    if (op == "create") pending_creation_ = options ? *options : WikiOptions{};
    work_ = std::async(std::launch::async, [this, op, path, preset, id, initialize_git = pending_creation_.git, arguments = std::move(arguments),
        gate = gate_, control, doc = std::move(doc), access = native_access()]() mutable {
        const auto progress = [&](commands::BuildStep step) { control->advance(step); };
        if (op == "export_game") {
            doc.saved["export"] = commands::export_game(doc.root, catalog_, doc.base, access, progress);
            return doc;
        }
        if (op == "compose") {
            const auto report = [&](std::string message) {
                std::lock_guard lock(control->progress_lock);
                control->production = std::move(message);
            };
            auto summary = compose(doc, catalog_, arguments, control->stop.get_token(), report);
            report({});
            auto published = doc.publish(catalog_, op, id, {}, progress, access);
            published.saved["production"] = std::move(summary);
            return published;
        }
        if (op == "reload") {
            doc.current.change(doc.root, catalog_, arguments);
            if (!doc.dirty()) reject("E_UNCHANGED", "No changes to apply");
            return doc.publish(catalog_, op, id, [&](const Json& project, const Json& lock, const Json& receipt) {
                gate->verify(project, lock, receipt);
            }, progress);
        }
        if (op == "script" || op == "gameplay") {
            // Both edits stay in the private draft until the same Player smoke test succeeds.
            if (op == "gameplay" && arguments.contains("loadout")) {
                auto slots = arguments.at("loadout");
                arguments.erase("loadout");
                if (!slots.is_null()) {
                    const auto entity = slots.at("entity");
                    slots.erase("entity");
                    doc.current.change(doc.root, catalog_, {{"op","scene"},{"field","loadout"},
                        {"entity",entity},{"value",slots}});
                }
            }
            commands::edit_combat_script(doc.current.project, catalog_, arguments, doc.dirty());
        }
        if (op == "create" || op == "open") {
            if (op == "create") commands::create_project(path, preset_file(preset), catalog_, arguments,
                [&] { progress(commands::BuildStep::publish); },
                [&](const fs::path& staging) { prepare_game_project(staging, initialize_git); });
            return open_project(path, catalog_);
        }
        if (op == "asset_reimport") {
            const auto result = commands::reimport_asset(doc.root, arguments);
            auto updated = Document::load(doc.root, catalog_, doc.current.selected);
            updated.saved["reimport"] = result;
            return updated;
        }
        if (op == "refresh") return Document::load(doc.root, catalog_, doc.current.selected);
        return doc.publish(catalog_, op, id, {}, progress, access);
    });
    work_control_ = std::move(control);
    begin_job(id, op, play_after_job_ ? "Player 빌드 및 검증 중" : "작업 중");
    if (op == "create" || op == "open") {
        open_error_.clear();
        job_["project"] = utf8(path.filename());
    }
    log(op + "  /  작업 시작");
    touch();
}

void Editor::poll_reload()
{
    if (!gate_ || gate_->released) return;
    try {
        if (gate_->pending.valid()) {
            if (gate_->pending.wait_for(0ms) != std::future_status::ready) return;
            auto next = gate_->pending.get();
            play_.begin_reload(document_.root, next.project, next.lock, next.receipt);
            job_["detail"] = "실행 상태 복원 중";
        } else if (play_.reload_ready()) {
            gate_->release();
        } else if (!play_.reloading()) {
            auto detail = play_.state().at("reload").value("error","");
            gate_->release(detail.empty() ? "Game was stopped" : detail);
        }
    } catch (const std::exception& e) {
        gate_->release(describe(e));
    }
}

void Editor::poll_work()
{
    if (!work_.valid()) return;
    if (work_.wait_for(0ms) != std::future_status::ready) {
        if (work_control_ && job_.at("status") == "running" && !play_.reloading() && job_.at("op") != "create") {
            if (job_.at("op") == "compose") {
                std::lock_guard lock(work_control_->progress_lock);
                if (!work_control_->production.empty()) {
                    job_["detail"] = work_control_->production;
                    return;
                }
            }
            switch (work_control_->step.load()) {
            case commands::BuildStep::configure: job_["detail"] = "빌드 설정 중"; break;
            case commands::BuildStep::compile: job_["detail"] = "Player 컴파일 중"; break;
            case commands::BuildStep::verify: job_["detail"] = "DX12 실행 검증 중"; break;
            case commands::BuildStep::publish: job_["detail"] = "변경 반영 중"; break;
            }
        }
        return;
    }
    const auto op = job_.at("op").get<std::string>();
    try {
        auto result = work_.get();
        if (gate_) play_.commit_reload();
        if (op == "export_game") {
            last_export_ = result.saved.at("export");
            job_["export"] = last_export_;
            log("Windows 내보내기 완료  /  " + last_export_.at("archive").get<std::string>());
            panel("modules").open = true;
            focus_panel_ = "modules";
        } else {
            install(std::move(result));
            wiki_installed(op);
        }
        if (op == "compose") {
            job_["production"] = document_.saved.at("production");
            job_["verification"] = verification();
        }
        if (op == "gameplay" || op == "script") {
            gameplay_tab_ = op == "gameplay";
            script_text_ = document_.saved.at(op).at("source").get<std::string>();
            panel("script").open = true;
            focus_panel_ = "script";
        }
        if (op == "create" || op == "open") {
            job_["project"] = document_.saved.at("name");
            scan_projects();
        }
        if (play_after_job_) start_play();
        job_.update({{"status", "succeeded"}, {"revision", revision()}, {"detail", "완료"}});
        log(std::format("{}  /  완료  ·  r{}", op, revision()));
        if (close_after_job_) request_close();
    } catch (const std::exception& e) {
        if (gate_) play_.cancel_reload();
        if (work_control_ && work_control_->phase == WorkControl::cancelled) {
            job_.update({{"status","cancelled"}, {"code","E_CANCELLED"}, {"detail","취소됨"}});
            log(op + "  /  취소됨");
        } else {
            fail(e);
            job_.update({{"status", "failed"}, {"code", error_code(e)}, {"detail", describe(e)}});
        }
    }
    job_["elapsed_ms"] = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started_).count();
    gate_.reset();
    work_control_.reset();
    play_after_job_ = close_after_job_ = false;
    touch();
}

void Editor::start_play()
{
    auto& scene = panel("scene");
    scene.open = true;
    focus_panel_ = scene.id;
    play_.start(window_, document_.root, catalog_, revision(), native_access());
    log("저장된 장면에서 PlayWorld 시작");
}

void Editor::request_close()
{
    if (busy() || unsaved() || assistant_.valid()) {
        close_requested_ = true;
        return;
    }
    closing_ = true;
    ask_stop_.request_stop();
    play_.stop();
}

void Editor::apply(const Json& command, bool local)
{
    validate_shape(command);
    const auto op = command.at("op").get<std::string>();
    if (closing_) reject("E_BUSY", "Editor closing");
    if (op == "open_project" || op == "create_project") {
        if (unsaved()) reject("E_UNSAVED", "Save the current project before switching");
        if (!can_edit() || assistant_.valid() || send_) reject("E_BUSY", "Stop the Game or finish the current operation");
    } else if (document_.root.empty() && op != "cancel_job") {
        reject("E_PROJECT", "Create or open a project first");
    }
    if (native_game()) {
        if (op == "profile" || op == "gameplay" || op == "script" || op == "compose" ||
            op == "quick_save" || op == "quick_load")
            reject("E_GAME_PROFILE", "이 게임은 자체 규칙과 저장 방식을 사용합니다. 프로젝트 설정을 확인하세요.");
        if (local && script_changed_ && op == "save") {
            script_changed_ = false;
            try {
                apply({{"op","game_setting"},{"key",native_script_key_},{"value",script_text_}}, true);
            } catch (...) {
                script_changed_ = true;
                close_after_job_ = false;
                throw;
            }
        }
        const bool publish = op == "play" || op == "build" || op == "export_game" || (op == "save" && dirty_) ||
            (op == "undo" && document_.past.empty()) || (op == "redo" && document_.future.empty());
        if (publish && !trust_native_) {
            if (!local) reject("E_GAME_TRUST", "에디터에서 이 프로젝트의 로컬 빌드와 실행을 허용하세요.");
            native_pending_ = command;
            open_trust_ = true;
            return;
        }
    }
    if (op == "asset_studio") {
        const auto action = command.at("action").get<std::string>();
        if (command.contains("revision") && command.at("revision") != asset_client_.snapshot().at("revision"))
            reject("E_STALE_CONTEXT", "에셋 목록이 변경되었습니다. 최신 버전을 확인하세요.");
        if (action == "navigate" || action == "preview") {
            if (action == "navigate") asset_ui_.apply(command);
            else compositor_.preview().apply(command.at("options"));
            advanced_assets_ = false;
            panel("character").open = true;
            focus_panel_ = "character";
            asset_client_.open();
        } else {
            if (action != "pause" && action != "sync" && !can_edit())
                reject("E_BUSY", "게임을 멈추고 편집 작업을 마친 후 시도하세요.");
            asset_client_.request(command, local);
            if (action == "sync") sync_assets_ = true;
        }
    } else if (op == "cancel_job") {
        if (job_.value("id", "") != command.at("id").get_ref<const std::string&>() || !work_control_ || !work_control_->cancel())
            reject("E_JOB_NOT_CANCELLABLE", "이미 반영 중이거나 취소할 수 없는 작업입니다.");
        if (gate_) {
            gate_->release("작업을 취소했습니다.");
            play_.cancel_reload();
        }
        job_.update({{"status","cancelling"}, {"detail","현재 단계 종료 후 취소"}});
        close_after_job_ = false;
    } else if (op == "open_project") {
        start_work("open", fs::u8path(command.at("path").get_ref<const std::string&>()));
    } else if (op == "create_project") {
        if (command.at("target") != "windows-x64") reject("E_TARGET", "Only windows-x64 is supported");
        const auto name = command.at("name").get<std::string>();
        require(!name.empty());
        if (const auto error = project_name_error(name); !error.empty()) reject("E_PROJECT_CREATE", error);
        const auto preset = command.at("preset").get<std::string>();
        const auto preview = commands::preview_project(preset_file(preset), catalog_, command.at("fields"));
        WikiOptions choices;
        choices.git = command.value("git", false);
        choices.enabled = command.value("wiki", false);
        start_work("create", workspace_ / fs::u8path(name), preset, preview.at("changes"), command.at("request_id"), &choices);
        job_["request_sha256"] = modules::sha256(command.dump());
    } else if (op == "asset_settings" && command.at("visible") == false) {
        if (busy()) reject("E_BUSY", "Wait for the current job");
        require(!asset_options_.is_null() && asset_options_.at("asset_id") == command.at("asset_id"));
        asset_options_ = nullptr;
    } else if (op == "compose") {
        if (!can_edit() || dirty_) reject("E_UNSAVED", "플레이를 멈추고 장면과 Luau 초안을 먼저 저장하세요.");
        if (command.at("allow_art") == true && !allow_art_)
            reject("E_PERMISSION", "추가 ChatGPT 사용은 현재 프로젝트의 AI 어시스턴트에서 직접 허용하세요.");
        if (asset_client_.snapshot().at("running") == true || asset_client_.pending())
            reject("E_BUSY", "진행 중인 에셋 등록이 끝난 다음 제작할 수 있습니다.");
        start_work(op, {}, {}, command, command.at("request_id").get<std::string>());
        job_["request_sha256"] = modules::sha256(command.dump());
        job_["project_id"] = document_.saved.at("project_id");
    } else if (op == "script" || op == "gameplay") {
        if (!can_edit() || dirty_) reject("E_UNSAVED", "Finish editing and stop the Game before changing scripts");
        start_work(op, {}, {}, command);
    } else if (op == "profile" && play_.active()) {
        if (!can_configure()) reject("E_BUSY", "Another Game operation is in progress");
        start_work("reload", {}, {}, command);
    } else if (op == "panel") {
        auto& p = panel(command.at("panel").get<std::string>());
        p.open = command.at("visible").get<bool>();
        if (p.open) focus_panel_ = p.id;
    } else if (op == "quick_save" || op == "quick_load") {
        if (!play_.active() || !can_configure()) reject("E_PLAY_MODE", "Wait for an active or paused Game");
        const auto id = kernel::Uuid::generate().str();
        if (op == "quick_save") play_.quick_save();
        else play_.quick_load();
        begin_job(id, op, op == "quick_save" ? "게임 저장 중" : "게임 불러오는 중");
    } else if (op == "stop") {
        if (busy()) reject("E_BUSY", "Wait for the Game operation to finish");
        if (!play_.active()) reject("E_PLAY_MODE", "Game is stopped");
        play_.stop();
    } else if (op == "resume" || op == "pause" || op == "step") {
        if (busy() || !play_.active() || play_.state().at("mode") != (op == "pause" ? "playing" : "paused"))
            reject("E_PLAY_MODE", "The requested game control is disabled");
        if (op == "step") play_.step();
        else play_.pause(op == "pause");
    } else if (op == "select" || op == "focus") {
        const auto id = command.at("entity").is_null() && op == "select" ? "" : command.at("entity").get<std::string>();
        if ((!id.empty() || !command.at("entity").is_null()) && !find_entity(draft().scene, id))
            reject("E_ENTITY", "Unknown entity");
        if (op == "focus") viewport_.focus(id);
        viewport_.cancel_preview();
        document_.current.selected = id;
        editing_id_.clear();
        drag_id_.clear();
        reveal_ = !id.empty();
    } else if (op == "grid") viewport_.grid = command.at("enabled").get<bool>();
    else if (op == "snap") viewport_.snap = command.at("enabled").get<bool>();
    else if (op == "camera") viewport_.set_camera(command.at("value"));
    else if (op == "reset_view") viewport_.reset();
    else if (op == "tool") {
        auto tool = command.at("tool").get<std::string>();
        require(tool == "select" || tool == "move" || tool == "rotate" || tool == "scale");
        tool_ = std::move(tool);
    } else {
        if (!can_edit()) reject("E_BUSY", "Stop the player or wait for the current job");
        if (op == "asset_reimport" || op == "asset_settings") {
            if (dirty_) reject("E_UNSAVED", "Save the draft before reimporting assets");
            const auto& id = command.at("asset_id");
            const auto& assets = document_.saved.at("assets");
            const auto item = std::ranges::find_if(assets, [&](const Json& entry) { return entry.at("asset_id") == id; });
            if (item == assets.end()) reject("E_ASSET_STALE", "Asset not listed");
            if (op == "asset_settings") {
                asset_id_ = id.get<std::string>();
                asset_options_ = *item;
                panel("assets").open = true;
                focus_panel_ = "assets";
            } else {
                if (item->at("key") != command.at("expected_key")) reject("E_ASSET_STALE", "Asset changed");
                auto request = command;
                request.erase("op");
                request["expected_revision"] = revision();
                request["expected_source"] = item->at("source");
                request["expected_variants"] = item->at("variants");
                start_work(op, {}, {}, std::move(request));
            }
        } else if (op == "export_game") {
            if (!native_game()) reject("E_GAME_PROFILE", "이 프로젝트는 게임 모듈이 없습니다.");
            if (dirty_) reject("E_UNSAVED", "내보내기 전에 변경 사항을 저장하세요.");
            start_work(op);
        } else if (op == "refresh" || op == "build" || op == "play" || op == "save") {
            if (op == "refresh" && dirty_) reject("E_UNSAVED", "Save the draft before refreshing");
            if (op == "save" && !dirty_) return;
            const auto& build = document_.saved.at("build");
            if (op == "play" && !native_game() && !dirty_ && !build.is_null() && build.at("configuration") == "development" &&
                build.at("cmake_config") == "Release" && build.at("studio_ready") == true &&
                assets::read_vfx_catalog(document_.root, draft().project.at("settings")).effects == document_.saved.at("vfx")) start_play();
            else start_work(op);
        } else {
            Draft next;
            if (op == "undo" || op == "redo") {
                const bool undo = op == "undo";
                if (!(undo ? document_.can_undo() : document_.can_redo())) reject("E_HISTORY_EMPTY", "No such history entry");
                const auto& history = undo ? document_.past : document_.future;
                if (history.empty()) {
                    start_work(op);
                    return;
                }
                next = history.back();
            } else {
                require(op == "scene" || op == "profile" || op == "prefab" ||
                        op == "project_section" || op == "toon_settings" || op == "game_setting");
                next = draft();
                next.change(document_.root, catalog_, command);
                if (next.same_data(draft())) {
                    viewport_.cancel_preview();
                    return;
                }
            }
            if (op != "game_setting") load_view(document_, next);
            reveal_ = next.selected != selected();
            document_.accept(std::move(next), op);
            dirty_ = document_.dirty();
            ++edit_revision_;
            sync_settings();
            log((op == "undo" ? "실행 취소  /  " : op == "redo" ? "다시 실행  /  " : "") + draft().label);
        }
    }
    touch();
}

void Editor::submit(Json command)
{
    if (!local_) local_ = std::move(command);
}

void Editor::submit_edit(std::string field, Json value)
{
    submit({{"op", "scene"}, {"field", std::move(field)}, {"entity", selected()}, {"value", std::move(value)}});
}

Json Editor::verification() const
{
    Json pending{{"verified",false},{"source","none"},{"target","windows-x64"}};
    if (unsaved() || modifying_ || invalid_preview_) return pending;
    const auto& build = document_.saved.at("build");
    if (build.is_null()) return pending;
    if (play_.active()) {
        const auto& gpu = runtime_.at("gpu");
        if (busy() || runtime_.at("revision") != revision() || gpu.at("submitted_frames") == 0 ||
            gpu.at("errors") != 0 || gpu.at("software_adapter") != false || gpu.at("adapter") == "") return pending;
        return {{"verified",true}, {"source","live"}, {"target","windows-x64"}, {"revision",revision()},
                {"profile",draft().project.at("preset").at("id")}, {"adapter",gpu.at("adapter")},
                {"submitted_frames",gpu.at("submitted_frames")}, {"build_id",build.at("build_id")},
                {"engine_build_id",build.at("engine_build_id")}};
    }
    const auto& recorded = document_.saved.at("verification");
    if (!recorded.at("verified").get<bool>()) return pending;
    auto result = recorded;
    result["source"] = "recorded";
    return result;
}

Json Editor::state() const
{
    const auto stats = renderer_.stats();
    Json renderer{{"adapter",stats.adapter},{"submitted_frames",stats.submitted_frames},{"skinned_draws",stats.skinned_draws},
        {"software",stats.software_adapter},{"debug_layer",stats.debug_layer},{"fps",ImGui::GetIO().Framerate},
        {"errors",renderer_.validation_errors().size()}};
    auto diagnostic = events_;
    while (diagnostic.size() > 8) diagnostic.erase(diagnostic.begin());
    if (document_.root.empty()) {
        auto projects = Json::array();
        for (const auto& path : projects_) projects.push_back(utf8(path));
        return {{"startup",true},{"project",nullptr},{"project_id",nullptr},{"workspace",utf8(workspace_)},
            {"projects",std::move(projects)},{"renderer",std::move(renderer)},{"context",context()},{"engine",engine_version()},
            {"revision",revision()},{"edit_revision",edit_revision_},{"dirty",false},{"busy",busy() || modifying_},
            {"controls",controls_},{"diagnostics",std::move(diagnostic)},{"mode","stopped"},
            {"job",job_.contains("id") ? find_job(job_.at("id")) : job_}};
    }
    Json panels = Json::object();
    for (const auto& p : panels_) {
        panels[p.id] = {{"label", p.label}, {"open", p.open}, {"visible", p.visible && p.open},
                        {"focused", p.focused}, {"bounds", {p.pos.x, p.pos.y, p.size.x, p.size.y}}};
    }
    const bool asset_ui_visible = !advanced_assets_ && panels.at("character").at("visible").get<bool>();
    auto scene = draft().scene;
    for (auto& e : scene.at("entities")) {
        e["name"] = entity_name(e);
        auto info = commands::prefab_info(draft().project.at("settings"), e.at("id").get<std::string>());
        if (!info.is_null()) e["prefab"] = std::move(info);
    }
    auto runtime = runtime_;
    runtime.erase("run_log");
    runtime.erase("run_diagnostics");
    const auto& project = draft().project;
    auto history = document_.history();
    if (auto& list = history.at("entries"); list.size() > 32)
        list.erase(list.begin(), list.end() - 32);
    Json models = Json::array();
    const auto& generated = document_.saved.at("generated_models");
    for (const auto& asset : document_.saved.at("assets")) {
        const auto& id = asset.at("asset_id").get_ref<const std::string&>();
        if (!generated.contains(id) || asset.value("stale",false) ||
            !asset.at("source").get_ref<const std::string&>().starts_with("assets/generated/")) continue;
        auto info = generated.at(id);
        info["registered"] = Json::array({id});
        models.push_back(std::move(info));
        if (models.size() == 100) break;
    }
    for (const auto& item : asset_client_.snapshot().at("assets")) {
        if (models.size() == 100) break;
        Json ids = Json::array();
        for (const auto& version : item.at("versions")) {
            if (!version.is_object() || !version.contains("asset_id") || !version.at("asset_id").is_string()
                || version.at("asset_id") == "" || version.value("stale", false)) continue;
            ids.push_back(version.at("asset_id"));
        }
        models.push_back({{"name",item.value("name","")},{"category",item.value("category","")},
                          {"registered",std::move(ids)}});
    }
    return {{"registered_models",std::move(models)},{"renderer",std::move(renderer)},{"startup",false},{"project_path",utf8(document_.root)},
        {"settings",project.at("settings")},{"game_project",game_project_},{"wiki",wiki_state()},
        {"native_game", native_game() ? Json{{"trusted",trust_native_}, {"target",native_game()->at("target")},
                                              {"last_export",last_export_}} : Json(nullptr)},
        {"creation",creation_context(document_, allow_art_)},
        {"project", project.at("name")}, {"project_id", project.at("project_id")},
        {"preset", project.at("preset").at("id")}, {"revision", revision()}, {"edit_revision", edit_revision_},
        {"context", context()}, {"selected", selected().empty() ? Json(nullptr) : Json(selected())},
        {"panels", panels}, {"controls", controls_}, {"scene", std::move(scene)},
        {"asset_studio", {{"library",asset_client_.state()},{"ui",asset_ui_.state(asset_ui_visible)},
                          {"preview",compositor_.preview().state()},{"advanced",advanced_assets_},
                          {"refreshing",asset_refresh_.valid()}}},
        {"viewport", viewport_.state(true)}, {"camera", view_state_.at("camera")}, {"tool", tool_},
        {"grid", viewport_.grid}, {"snap", viewport_.snap}, {"parameters", parameters_},
        {"modules", {{"bindings", project.at("bindings")}, {"roots", project.at("modules")},
            {"presets", document_.saved.at("presets")}, {"installed", document_.saved.at("installed")},
            {"activation_order", draft().activation_order}, {"unavailable", document_.saved.at("unavailable")}}},
        {"assets",document_.saved.at("assets")}, {"vfx",document_.saved.at("vfx")},
        {"verification", verification()}, {"build",document_.saved.at("build")},
        {"gameplay",document_.saved.at("gameplay")},{"script_tab",gameplay_tab_ ? "gameplay" : "script"},
        {"script",document_.saved.at("script")},{"script_draft",script_changed_ ? Json(script_text_) : Json(nullptr)},
        {"mode", runtime_.at("mode")}, {"runtime", std::move(runtime)}, {"history", std::move(history)},
        {"busy", busy() || modifying_}, {"dirty", unsaved()},
        {"job", job_.contains("id") ? find_job(job_.at("id")) : job_}, {"diagnostics", std::move(diagnostic)}};
}

Json Editor::dispatch(const Json& message)
{
    require(message.is_object());
    const auto op = message.at("op").get<std::string>();
    if (op == "state" && message.size() == 1) return state();
    if (op == "commands" && message.size() == 1) return command_list();
    if (op == "asset_library") {
        if (document_.root.empty()) reject("E_PROJECT", "Create or open a project first");
        return asset_client_.query(message);
    }
    if (op == "job" && message.size() == 2) {
        auto job = find_job(message.at("id").get<std::string>());
        if (job.is_null()) reject("E_JOB_NOT_FOUND", "No such job in this session");
        return job;
    }
    require(op == "action" && message.size() == 4 && message.contains("command") &&
            message.at("expected_revision").is_number_unsigned() && message.at("expected_context").is_string());
    const auto& command = message.at("command");
    // A disconnected creator may only have its original guards and client-generated UUID.
    if (command.is_object() && (command.value("op","") == "create_project" || command.value("op","") == "compose")) {
        validate_shape(command);
        const auto job = find_job(command.at("request_id"));
        if (!job.is_null()) {
            if (job.value("request_sha256","") != modules::sha256(command.dump()) ||
                (command.at("op") == "compose" && job.at("project_id") != document_.saved.at("project_id")))
                reject("E_REQUEST_CONFLICT", "The request ID already refers to a different operation");
            return {{"status","accepted"},{"job",job.at("id")},{"replayed",true},{"context",context()},{"revision",revision()}};
        }
    }
    if (message.at("expected_revision") != revision()) reject("E_STALE_REVISION", "Project revision changed");
    if (message.at("expected_context") != context()) reject("E_STALE_CONTEXT", "Editor state changed");
    const bool in_assets = asset_popup_idle_ && command.is_object() &&
        (command.value("op","") == "asset_studio" ||
         (command.value("op","") == "asset_reimport" && command.size() == 3) ||
         (command.value("op","") == "scene" &&
          command.value("field","") == "create_asset"));
    if ((modifying_ && !in_assets) || close_requested_ || closing_)
        reject("E_BUSY", "Finish the current interaction first");
    const auto was_busy = busy();
    apply(message.at("command"));
    const auto accepted = busy() && !was_busy;
    Json result{{"status", accepted ? "accepted" : "succeeded"}, {"context", context()}, {"revision", revision()},
                {"edit_revision", edit_revision_}, {"dirty", dirty_},
                {"selected", selected().empty() ? Json(nullptr) : Json(selected())}};
    if (accepted) result["job"] = job_.at("id");
    if (command.at("op") == "asset_studio" && command.at("action") != "navigate" && command.at("action") != "preview") {
        result["status"] = "accepted";
        result["asset_request"] = asset_client_.state().at("request").at("id");
    }
    return result;
}

void Editor::poll_assistant()
{
    if (assistant_.valid() && assistant_.wait_for(0ms) == std::future_status::ready) {
        try {
            auto response = assistant_.get();
            if (response.at("ok") == false) {
                provider_ = response.value("provider", Json(nullptr));
                const auto& err = response.at("error");
                reject(err.at("code").get<std::string>(), err.at("message").get<std::string>());
            }
            const auto& result = response.at("result");
            provider_ = result.value("provider", Json(nullptr));
            wiki_sources_ = result.value("wiki_sources", Json::array());
            if (result.at("status") == "answered") {
                answer_ = result.at("answer").get<std::string>();
            } else {
                const auto& command = result.at("command");
                const std::string op = command.at("op").get<std::string>();
                if ((op == "gameplay" || op == "script" || op == "compose") && result.contains("job"))
                    assistant_script_job_ = result.at("job").get<std::string>();
                const auto name = op == "scene" ? command.at("field").get<std::string>() : op;
                answer_ = name + (result.at("status") == "accepted" ? " 작업을 시작했습니다." :
                    dirty_ ? " 변경을 적용했습니다. 아직 저장하지 않았습니다." : " 명령을 실행했습니다.");
            }
            if (assistant_script_job_.empty()) last_image_.reset();
            log("Codex  /  " + result.at("status").get<std::string>());
        } catch (const std::exception& e) {
            assistant_error_ = error_code(e) + "  " + describe(e);
            log("Codex  /  " + error_code(e), error_code(e));
        }
    }
    if (!assistant_script_job_.empty()) {
        const auto job = find_job(assistant_script_job_);
        const auto status = job.is_object() ? job.value("status","") : "unknown";
        if (status == "running" || status == "cancelling") {
            answer_ = job.value("detail", "Player에서 게임 로직을 검증하고 있습니다.");
        } else {
            assistant_script_job_.clear();
            if (status == "succeeded") {
                last_image_.reset();
                if (job.contains("production")) {
                    assistant_result_job_ = job.at("id").get<std::string>();
                    const auto& made = job.at("production");
                    answer_ = "DX12 검증 후 저장했어요.";
                    if (!made.at("avatar").is_null()) answer_ += " 캐릭터 적용.";
                    if (!made.at("weapon").is_null()) answer_ += " 무기 장착.";
                    if (made.at("animated") == true) answer_ += " 동작 5종 적용.";
                    if (!made.at("props").empty()) answer_ += std::format(" 장면 모델 {}개 적용.", made.at("props").size());
                    if (!made.at("effects").empty()) answer_ += std::format(" 효과 {}개 변경.", made.at("effects").size());
                    if (made.at("gameplay") == true) answer_ += " 게임 로직 변경.";
                } else answer_ = "검증 후 저장했습니다. Luau 탭에서 코드를 보고 플레이로 확인하세요. 실행 취소로 되돌릴 수 있습니다.";
            } else {
                answer_ = job.is_null() ? "검증 이력을 확인하세요." : "변경을 적용하지 않았습니다.";
                if (job.is_object()) assistant_error_ = job.value("code","") + "  " + job.value("detail","");
            }
        }
    }
    if (!send_ || assistant_.valid()) return;
    assistant_script_job_.clear();
    assistant_result_job_.clear();
    send_ = false;
    last_image_ = std::move(paste_.image);
    last_prompt_ = std::exchange(prompt_, {});
    answer_.clear();
    assistant_error_.clear();
    provider_ = nullptr;
    ask_stop_ = {};
    assistant_ = std::async(std::launch::async, commands::ask_studio,
        pipe_id_, last_prompt_, revision(), context(), ask_stop_.get_token(), assistant_model_, assistant_effort_,
        last_image_ ? last_image_->file : fs::path{});
}

void Editor::update(bool minimized)
{
    poll_work();
    wiki_poll();
    if (asset_client_.poll()) {
        // Worker receipts and library revisions do not change scene guards.
        // Only a changed AssetDB binding below invalidates the editor context.
        const bool changed = asset_client_.reconcile(document_.saved.at("assets"));
        if (changed && !asset_client_.snapshot().at("running").get<bool>()) sync_assets_ = true;
    }
    if (asset_refresh_.valid() && asset_refresh_.wait_for(0s) == std::future_status::ready) {
        try {
            auto assets = asset_refresh_.get();
            if (refresh_root_ == document_.root && !busy() && document_.saved.at("assets") != assets) {
                document_.saved["assets"] = std::move(assets);
                asset_client_.reconcile(document_.saved.at("assets"));
                if (wiki_.value("automatic", false)) wiki_queue({{"op","sync"}}, "asset");
                touch();
            } else if (busy()) sync_assets_ = true;
        } catch (const std::exception& e) { if (refresh_root_ == document_.root) fail(e); }
    }
    if (sync_assets_ && !busy() && !play_.active() && !document_.root.empty() &&
        !asset_client_.pending() && !asset_client_.snapshot().at("running").get<bool>()) {
        sync_assets_ = false;
        refresh_root_ = document_.root;
        asset_refresh_ = std::async(std::launch::async, [root = refresh_root_] {
            return commands::list_assets(root).at("assets");
        });
    }
    poll_assistant();
    play_.update(game_.x, game_.y, minimized ? 0 : game_.width, minimized ? 0 : game_.height);
    poll_reload();
    runtime_ = play_.state();
    if (job_.at("status") == "running" && (job_.at("op") == "quick_load" || job_.at("op") == "quick_save") &&
        !play_.persisting()) {
        const auto& slot = runtime_.at("save");
        const bool saved = slot.at("phase") == "saved";
        const bool ok = saved || slot.at("phase") == "loaded";
        const auto detail = ok ? std::format("게임 {}  ·  Tick {}", saved ? "저장됨" : "복원됨", slot.at("tick").dump()) :
            slot.value("error", "Game operation interrupted");
        job_.update({{"status",ok ? "succeeded" : "failed"}, {"detail",detail}, {"revision",revision()},
            {"elapsed_ms",std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started_).count()}});
        if (!ok) job_["code"] = "E_SAVE";
        log(detail, ok ? "" : "E_SAVE");
        touch();
    }
    auto mode = runtime_.at("mode").get<std::string>();
    if (mode != last_mode_) {
        if (mode == "stopped" && runtime_.contains("verification")) {
            const auto& record = runtime_.at("verification");
            const auto& build = document_.saved.at("build");
            if (record.value("verified",false) && !build.is_null() && record.at("revision") == revision() &&
                record.at("project_id") == draft().project.at("project_id") && record.at("build_id") == build.at("build_id") &&
                record.at("engine_build_id") == build.at("engine_build_id")) {
                document_.saved["verification"] = record;
                if (wiki_.value("automatic", false)) wiki_queue({{"op","sync"}}, "tested");
            }
        }
        if (mode == "error") log(runtime_.value("error", "Player failed"), "E_PLAYER");
        else log("Player  /  " + mode);
        last_mode_ = mode;
        touch();
    }
    if (closing_ && !busy() && !play_.active() && !assistant_.valid() && wiki_tasks_.empty()) done_ = true;
    if (capture_) {
        if (capture_->expired || Clock::now() - capture_start_ > 5s) {
            compositor_.capture_ui = false;
            capture_->answer.set_value(error_reply("E_TIMEOUT", "Game preview did not arrive"));
            capture_.reset();
        } else if (capture_id_ == 0 || !play_.active() ||
            runtime_.at("capture").at("id") == capture_id_) compositor_.capture_ui = true;
    }
    if (frames_ < 3 || observation_) return;
    if (auto query = bridge_.next()) {
        try {
            if (!minimized && query->message == Json{{"op", "state"}}) {
                observation_ = query;
            } else if (query->message.is_object() && query->message.value("op","") == "wiki") {
                wiki_query(query);
            } else if (query->message == Json{{"op", "screenshot"}}) {
                if (private_wiki_frame_ || (panel("wiki").visible && wiki_.value("connected",false) && !wiki_.value("share",false)))
                    reject("E_WIKI_PRIVATE", "비공개 프로젝트 Wiki 패널을 숨긴 뒤 화면을 캡처하세요.");
                if (minimized) reject("E_BUSY", "Restore the editor window to capture it");
                if (capture_ || (encoding_.valid() && encoding_.wait_for(0ms) != std::future_status::ready))
                    reject("E_BUSY", "Capture in progress");
                capture_id_ = play_.active() && game_.width && runtime_.at("visible") == true ? play_.request_capture() : 0;
                capture_start_ = Clock::now();
                capture_ = query;
                compositor_.capture_ui = capture_id_ == 0;
            } else {
                auto result = dispatch(query->message);
                query->answer.set_value({{"ok", true}, {"result", std::move(result)}});
            }
        } catch (const std::exception& e) {
            query->answer.set_value(error_reply(error_code(e), describe(e)));
        }
    }
}

void Editor::after_present(unsigned width, unsigned height)
{
    ++frames_;
    if (observation_) {
        try {
            observation_->answer.set_value({{"ok", true}, {"result", state()}});
        } catch (const std::exception& e) {
            observation_->answer.set_value(error_reply(error_code(e), describe(e)));
        }
        observation_.reset();
    }
    if (!capture_ || !compositor_.capture_ui) return;
    compositor_.capture_ui = false;
    try {
        // A pending game capture can complete after a private panel has been opened.
        if (private_wiki_frame_) reject("E_WIKI_PRIVATE", "비공개 Wiki와 폴더 경로를 숨긴 뒤 화면을 캡처하세요.");
        auto bmp = capture_id_ ? play_.capture_bmp(capture_id_) : std::vector<std::byte>{};
        if (capture_id_ && bmp.empty()) reject("E_CAPTURE", "Could not read game preview");
        // Recycle one buffer. The worker owns the pixels and metadata of this exact frame.
        auto image = encoding_.valid() ? encoding_.get() : std::vector<std::byte>{};
        read_editor_bmp(renderer_, width, height, image);
        encoding_ = std::async(std::launch::async, [query = capture_, image = std::move(image), bmp = std::move(bmp),
            width, height, region = game_, rev = revision(), token = context()]() mutable {
            try {
                auto data = encode_base64(encode_png(image, width, height, bmp, region));
                if (!query->expired) {
                    Json result{{"mimeType", "image/png"}, {"revision", rev}, {"context", token}};
                    result["data"] = std::move(data);
                    Json response{{"ok", true}};
                    response["result"] = std::move(result);
                    query->answer.set_value(std::move(response));
                }
            } catch (const std::exception& e) {
                if (!query->expired) query->answer.set_value(error_reply(error_code(e), describe(e)));
            }
            return std::move(image);
        });
    } catch (const std::exception& e) {
        capture_->answer.set_value(error_reply(error_code(e), describe(e)));
    }
    capture_.reset();
}

}
