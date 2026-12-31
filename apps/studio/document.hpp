#pragma once

#include "engine/commands/authoring.hpp"
#include "engine/commands/native_game.hpp"
#include <deque>
#include <optional>

namespace maha::studio {
namespace fs = std::filesystem;
using modules::Json;

std::string utf8(const fs::path& path);
fs::path preset_file(const std::string& preset);
std::string entity_name(const Json& entity);
const Json* find_entity(const Json& scene, std::string_view id);

struct Draft {
    Json project, scene;
    std::string selected, label;
    Json activation_order;
    bool same_data(const Draft& other) const;
    void place_asset(const Json& value, const Json& assets);
    void change(const fs::path& root, const modules::Catalog& catalog, const Json& command);
};

using StagePlayer = std::function<void(const Json&, const Json&, const Json&)>;

struct Document {
    fs::path root;
    commands::ProjectSnapshot base;
    std::optional<Json> migrated_base;
    Json saved;
    Draft current;
    std::deque<Draft> past, future;

    static Document load(const fs::path& root, const modules::Catalog& catalog, std::string selected = {});
    std::string asset_name(const Json& asset) const;
    bool dirty() const;
    bool can_undo() const;
    bool can_redo() const;
    void accept(Draft draft, std::string_view op);
    Json inspect(const Draft& draft) const;
    Json history() const;
    Document publish(const modules::Catalog& catalog, std::string_view action, const std::string& request_id,
                     const StagePlayer& stage = {}, const commands::BuildProgress& progress = {},
                     commands::NativeAccess access = {}) const;
};
}
