#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/modules/catalog.hpp"

namespace maha::runtime {

struct RoleMesh {
    std::string role;
    kernel::Mat4 world;
    std::vector<contracts::RenderMeshDraw> parts;
    bool original{};
    // Draws below this role use its local coordinates, up to the next bound role.
    contracts::RenderSnapshot children;
};

// A game animates explicitly bound objects. Everything else retains the authored
// hierarchy, colors and primitives from the same PlayWorld the editor previews.
struct GameContent {
    std::string project_id;
    std::string sha256;
    std::uint64_t revision{};
    modules::Json values;
    modules::Json bindings;
    std::vector<RoleMesh> roles;
    contracts::RenderSnapshot environment;

    static GameContent load(const std::filesystem::path& manifest);
    void report(const std::filesystem::path& file, std::string_view adapter, bool software,
                std::uint64_t submitted_frames, std::size_t errors) const;
};
}
