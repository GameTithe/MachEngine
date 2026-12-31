#pragma once

#include "bridge.hpp"
#include "clipboard_image.hpp"
#include "asset_client.hpp"
#include "asset_ui.hpp"
#include "compositor.hpp"
#include "document.hpp"
#include "play_session.hpp"
#include "viewport.hpp"

#include <array>
#include <chrono>
#include <deque>
#include <future>
#include <memory>
#include <optional>

namespace maha::studio {
struct Panel {
    const char* id;
    const char* title;
    const char* label;
    bool open{true}, visible{}, focused{};
    ImVec2 pos{}, size{};
};

enum class Glyph { none, play, pause, step, stop, save, undo, redo, build, cube, move, select, rotate, scale,
    plus, grid, magnet, target, arrow, sparkle, camera, group, cross, file, diamond, reload, folder, list, settings };

struct Theme {
    float scale{1};
    ImFont* regular{};
    ImFont* bold{};
    ImFont* mono{};
    void apply(float dpi);
};

class Editor {
public:
    Editor(void* window, fs::path workspace, fs::path project, std::string pipe, Theme& theme,
           render::Dx12Renderer& renderer, Compositor& compositor, modules::Catalog catalog,
           fs::path model_path = fs::u8path(MAHA_SOURCE_ROOT) / "out" / "studio" / "assistant-model.txt",
           Attachment (*read_image)() = clipboard_image);
    ~Editor();
    void configure_native_session(bool hidden, bool trusted);
    void update(bool minimized);
    void reset_layout() { reset_layout_ = true; }
    void draw();
    const Json& controls() const { return controls_; }
    void after_present(unsigned width, unsigned height);
    void request_close();
    bool done() const { return done_; }
    bool busy() const { return work_.valid() || play_.persisting() || asset_refresh_.valid(); }
    const contracts::RenderSnapshot& snapshot() const
    {
        static const contracts::RenderSnapshot ui_only{};
        return edit_view_visible_ ? viewport_.snapshot() : ui_only;
    }
    std::wstring title() const;
private:
    void* window_;
    fs::path workspace_;
    std::string pipe_id_;
    Theme& theme_;
    render::Dx12Renderer& renderer_;
    Compositor& compositor_;
    modules::Catalog catalog_;
    Document document_{};
    bool trust_native_{}, hidden_{}, open_trust_{};
    Json native_pending_, last_export_;
    const Json* native_game() const { return commands::native_game(draft().project); }
    commands::NativeAccess native_access() const;
    void native_settings(const Json& game);
    void native_sources();
    void native_dialog();
    Viewport viewport_;
    PlaySession play_;
    Bridge bridge_;
    Region game_{};
    bool edit_view_visible_{};
    std::string style_, tool_{"move"}, context_id_, last_mode_{"stopped"}, last_view_;
    std::uint64_t serial_{}, edit_revision_{};
    bool done_{}, close_requested_{}, closing_{}, reset_layout_{}, reveal_{}, pending_new_{};
    bool modifying_{}, invalid_preview_{}, dirty_{}, play_after_job_{}, close_after_job_{};
    std::array<Panel, 12> panels_{{
        {"hierarchy", "계층 구조###hierarchy", "계층 구조"},
        {"scene", "장면###scene", "장면"},
        {"inspector", "인스펙터###inspector", "인스펙터"},
        {"assets", "에셋###assets", "에셋"},
        {"modules", "프로젝트 설정###modules", "프로젝트 설정"},
        {"console", "콘솔###console", "콘솔"},
        {"history", "히스토리###history", "히스토리"},
        {"script", "Luau###script", "Luau"},
        {"character", "AI 에셋###character", "AI 에셋 스튜디오"},
        {"vfx", "이펙트###vfx", "이펙트 제작"},
        {"wiki", "프로젝트 Wiki###wiki", "프로젝트 Wiki"},
        {"assistant", "AI 어시스턴트###assistant", "AI 어시스턴트"},
    }};
    std::string focus_panel_, current_panel_, filter_, new_name_, open_path_, open_error_;
    bool pending_open_{};
    struct ProjectChoices {
        std::string style{"maha.render.toon"}, camera{"maha.camera.third_person"};
        std::string preset() const;
    } new_choices_;
    struct WikiOptions {
        bool enabled{}, external{}, automatic{true}, share{}, git{};
        std::string directory;
        Json attachment() const;
    } new_wiki_, link_wiki_, pending_creation_;
    struct WikiTask {
        Json input;
        std::shared_ptr<Query> query;
        std::uint64_t session;
    };
    std::deque<WikiTask> wiki_tasks_;
    std::future<Json> wiki_worker_;
    std::uint64_t wiki_session_{};
    std::chrono::steady_clock::time_point next_wiki_poll_{};
    Json wiki_ = Json::object(), game_project_ = Json::object();
    Json wiki_hits_, wiki_note_, wiki_graph_, wiki_sources_;
    std::string wiki_error_, wiki_search_, wiki_filter_;
    bool wiki_focus_note_{}, wiki_focus_audit_{}, wiki_scroll_top_{}, private_wiki_frame_{};
    enum class WikiTab { audit, notes, settings } wiki_tab_{WikiTab::audit};
    int wiki_first_{};
    bool wiki_restore_tab_{};
    void wiki_panel();
    void wiki_contents(bool expanded);
    void wiki_options(WikiOptions& options, bool creating);
    void wiki_browse(WikiOptions& options);
    void wiki_queue(Json action, std::string_view event, std::shared_ptr<Query> query = {});
    void wiki_query(const std::shared_ptr<Query>& query);
    void wiki_poll();
    void wiki_installed(const std::string& op);
    Json wiki_state() const;
    std::string name_edit_, editing_id_, drag_id_, new_error_, asset_id_, character_asset_id_;
    AssetClient asset_client_;
    AssetUi asset_ui_;
    bool advanced_assets_{}, sync_assets_{}, asset_popup_idle_{};
    std::future<Json> asset_refresh_;
    fs::path refresh_root_;
    void* character_process_{};
    void* vfx_process_{};
    std::string vfx_status_;
    std::string character_status_;
    float character_position_[3]{0, 0, 0.5f};
    Json asset_options_;
    std::array<float, 4> drag_value_{};
    std::string module_filter_;
    Json parameters_, new_overrides_ = Json::object(), field_edits_ = Json::object();
    Json new_preview_, preview_overrides_;
    std::string preview_preset_, preview_error_, pending_role_preset_;
    std::optional<Json> local_;
    std::vector<fs::path> projects_;
    Json controls_, job_, events_ = Json::array(), view_state_, runtime_;
    struct WorkControl;
    std::shared_ptr<WorkControl> work_control_;
    std::deque<Json> recent_jobs_;
    struct ReloadGate;
    std::shared_ptr<ReloadGate> gate_;
    std::string script_text_;
    std::string native_script_key_;
    bool script_changed_{}, gameplay_tab_{};
    std::future<Document> work_;
    std::shared_ptr<Query> capture_, observation_;
    std::future<std::vector<std::byte>> encoding_;
    unsigned frames_{};
    std::uint32_t capture_id_{};
    std::chrono::steady_clock::time_point capture_start_{}, started_{};
    PromptPaste paste_;
    Attachment last_image_;
    std::string prompt_, last_prompt_, answer_, assistant_error_;
    std::string assistant_model_, assistant_script_job_, assistant_result_job_;
    bool model_save_failed_{};
    fs::path assistant_model_path_;
    struct ModelOption {
        std::string id, name;
        std::vector<std::string> efforts;
    };
    std::vector<ModelOption> model_options_;
    std::string model_search_, assistant_effort_, default_model_;
    void load_models();
    void model_picker(bool enabled);
    const ModelOption* selected_model() const;
    bool supports_effort(std::string_view effort) const;
    static bool valid_model_id(std::string_view id);
    bool valid_model() const { return assistant_model_.empty() || valid_model_id(assistant_model_); }
    void save_model();
    Json provider_;
    bool send_{}, allow_art_{};
    std::stop_source ask_stop_;
    std::future<Json> assistant_;

    Panel& panel(std::string_view id);
    void touch() { ++serial_; }
    std::string context() const;
    std::uint64_t revision() const { return document_.base.revision; }
    bool can_edit() const { return !busy() && !play_.active() && !closing_ && !script_changed_; }
    bool can_configure() const;
    bool unsaved() const { return dirty_ || script_changed_; }
    const Draft& draft() const { return document_.current; }
    const std::string& selected() const { return draft().selected; }
    const Json* selection() const { return find_entity(draft().scene, selected()); }
    void sync_settings();
    void log(std::string message, std::string code = {});
    void fail(const std::exception& e);
    void load_view(const Document& document, const Draft& next);
    void install(Document next);
    void start_work(std::string op, const fs::path& path = {}, const std::string& preset = {}, Json arguments = {},
                    std::string id = {}, const WikiOptions* options = nullptr);
    void begin_job(const std::string& id, const std::string& op, const char* detail);
    bool cancellable() const;
    Json find_job(const std::string& id) const;
    Json verification() const;
    void poll_work();
    void poll_reload();
    void script_panel();
    void apply_script();
    void poll_assistant();
    void start_play();
    void scan_projects();
    void apply(const Json& command, bool local = false);
    void submit(Json command);
    void submit_edit(std::string field, Json value);
    Json dispatch(const Json& message);
    Json state() const;
    void record(std::string id, std::string label, bool enabled, Json command = {}, Json value = {},
                std::string_view kind = "button");
    bool button(const char* id, const char* label, Glyph glyph, bool enabled = true, Json command = {},
                bool accent = false, float width = 0, const char* tip = nullptr);
    void toolbar();
    void statusbar();
    void dockspace();
    void shortcuts();
    void dialog();
    void startup();
    void project_browser();
    void project_setup();
    std::string project_name_error(const std::string& name) const;
    void role_choices(bool creating, const Json& bindings, const Json& parameters);
    enum class ChoiceArea { project, settings, toolbar };
    void module_choices(ChoiceArea area, bool compact = false, std::string_view role = {});
    void parameter_row(const std::string& key, const Json& field, bool creating = false, bool inspector = false);
    void game_settings(const Json& parameters, bool creating = false);
    void hierarchy();
    void inspector();
    void scene();
    void assets();
    void character_panel();
    void vfx_panel();
    void asset_options(const Json& asset);
    void modules_panel();
    void console();
    void history();
    void assistant();
    void transform_row(const char* label, const char* key, const Json& source, float speed);
    void color_row(const Json& source);
};
}
