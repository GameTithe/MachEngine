#pragma once

#include "asset_ui.hpp"
#include "model_preview.hpp"
#include "style.hpp"
#include <imgui_stdlib.h>
#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace maha::studio::asset_ui {
using Options = std::vector<std::pair<std::string, std::string>>;

const Json& field(const Json& object, const char* key);
const Json& list(const Json& object, const char* key);
const Json& by_id(const Json& items, const std::string& id);
const Json& current_version(const Json& asset, const std::string& requested = {});
const std::string& text(const Json& object, const char* key);
bool flag(const Json& object, const char* key);
int number(const Json& object, const char* key, int fallback = 0);
std::string trim(std::string_view input);
fs::path reference_path(const std::string& name, bool local = false);
std::string job_title(const Json& item);
std::string version_label(const Json& version);
std::string score_label(const Json& version);
bool critical(const Json& version);
ImU32 score_color(const Json& version);
std::string category_label(const Json& snapshot, const std::string& id);
std::string style_label(const Json& style);
Options choices(const Json& items, const char* label = "label");
void wrap(const std::string& line, ImU32 color = ui::ink);
void tip(const char* message);
void clip_label(ImVec2 min, ImVec2 max, const std::string& label, ImU32 color);
void next(float need);

struct Generate {
    bool bulk{}, visual{true}, repair{true}, variation{};
    int attempts{1};
    std::string name, prompt, category{"character"}, image, style;
    std::string asset, version, origin;
    bool local_image{};
};
struct MetadataField {
    std::string original, value;
    bool editing{};
};
struct Metadata {
    MetadataField name, folder, tags;
};
struct QueueIndex {
    Json revision;
    std::vector<std::size_t> all, active, pending, failed, done;
    bool generates{}, review{};
    void update(const Json& snapshot);
};
struct StyleDraft {
    std::string id, name, art, proportions, material, palette, detail, description;
    int version{};
    bool builtin{}, duplicate{};
    std::vector<std::string> images;
    std::string prompt, category{"character"};
    std::string local_preview;
    bool modified{};
    void load(const Json& style);
    Json json() const;
};
struct ArtIndex {
    std::size_t job{};
    std::vector<std::pair<std::size_t, std::size_t>> images;
};
struct UiState {
    std::map<std::string, ArtIndex> art;
    std::string art_image, art_job, displayed_art;
    fs::path project;
    std::string tab{"library"}, detail{"model"};
    std::string selected, version, reference, search, category, folder, sort{"newest"};
    bool favorites{}, expanded{}, inspect{};
    Json filter_key;
    std::vector<std::size_t> filtered;
    Options folders;
    std::array<float,3> position{0,0,.5f};
    std::string filter_job, notice;
    QueueIndex jobs;
    bool review_visual{true}, review_repair{true};
    std::string compare_source{"concept"};
    std::map<std::string, Metadata> metadata;
    Generate generate;
    StyleDraft style;
    Json controls = Json::array();
    Json awaiting;
    std::size_t previous_count{};
    double requested{}, next_sync{};
    std::string zoom_path;
    bool show_image{};
};

struct Frame {
    UiState& data;
    Theme& theme;
    void* window;
    const fs::path& root;
    const Json& snapshot;
    bool can_edit, pending;
    const AssetUi::Submit& submit;
    ModelPreview& preview;
    float s;
    bool saved;
    bool popup{};
    bool sent{};
    bool inline_filters{};
    bool running() const;
    bool ready() const;
    void record(const std::string& id, const std::string& label, bool enabled = true,
                const char* kind = "button", const Json& command = {});
    void send(Json message);
    bool button(const std::string& id, const char* label, bool enabled = true, bool primary = false,
                bool active = false, float width = 0, Glyph glyph = Glyph::none);
    bool combo(const std::string& id, const char* label, std::string& value, const Options& options,
               float width = -1);
    bool entry(const std::string& id, const char* label, std::string& value, const char* hint,
               int rows = 1, float width = -1);
    bool check(const std::string& id, const char* label, bool& value);
    std::string choose_image();
    fs::path path(const std::string& name, bool local = false) const;
    void draw_image(const fs::path& source, ImVec2 min, ImVec2 max, unsigned resolution);
    void picture(const std::string& id, const std::string& file, float height, bool local = false);
    void navigation();
    void base();
    void render();
    void footer();
    void library();
    void grid(const std::vector<const Json*>& filtered);
    void filters(float limit = 0);
    void update_index();
    void select(const Json& asset, const Json& version);
    void favorite(const Json& asset);
    void drag(const Json& asset, const Json& version);
    void inspector(const Json& asset, const Json& version);
    void history(const Json& asset, const Json& version);
    void artwork(const ArtIndex& index);
    void quality(const Json& asset, const Json& version);
    void compare(const Json& asset, const Json& version);
    void metadata(const Json& asset, const Json& version);
    void begin_variant(const Json& asset, const Json& version, bool variation);
    void generation();
    void generation_form();
    void history_queue(bool side = false);
    void styles();
    void style_form();
    void style_preview();
    void reconcile();
};
}
