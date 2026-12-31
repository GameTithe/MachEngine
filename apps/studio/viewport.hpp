#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/render/render_graph.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <imgui.h>
#include <nlohmann/json.hpp>

namespace maha::studio {

struct GroundLimits {
    double min_scale;
    double max_scale;
};

struct ViewportEvent {
    std::optional<std::string> selection;
    std::string entity;
    std::string field;
    nlohmann::json value;
    double flight_speed{};
};

class Viewport {
public:
    Viewport();
    ~Viewport();
    Viewport(Viewport&&) noexcept;
    Viewport& operator=(Viewport&&) noexcept;

    void load(const std::filesystem::path& project, const nlohmann::json& inspected);
    const render::SceneStyleShaders& shaders() const;
    const contracts::RenderSnapshot& snapshot() const;

    ViewportEvent draw(ImTextureID texture, ImVec2 size, std::string_view selected,
        std::string_view tool, bool editable = true);
    void sync(std::string_view selected, std::string_view tool, bool editable, bool visible);
    nlohmann::json state(bool inspect_picks = false) const;
    std::optional<nlohmann::json> ground_position(ImVec2 cursor) const;
    std::optional<GroundLimits> ground_limits(std::string_view id) const;
    void set_camera(const nlohmann::json& camera);
    void focus(std::string_view id);
    void reset();

    void preview(std::string_view id, std::string_view field, const nlohmann::json& value);
    void cancel_preview();

    bool grid{true};
    bool snap{};

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
