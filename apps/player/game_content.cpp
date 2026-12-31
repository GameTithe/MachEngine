#include "game_content.hpp"
#include "asset_render_session.hpp"
#include "engine/assets/ready.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/world/world.hpp"
#include "modules/maha.render.toon/toon.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_danimation();
}

namespace maha::runtime {
namespace {
using modules::Json;
namespace fs = std::filesystem;

template<class T> T checked(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + " " + result.error().message);
    return std::move(*result);
}

fs::path asset_root(const fs::path& path, const Json& doc)
{
    const auto directory = path.parent_path();
    if (doc.at("mode") == "package") return directory;
    if (doc.at("mode") == "studio" && directory.filename() == "runtime" &&
        directory.parent_path().filename() == ".maha") return directory.parent_path().parent_path();
    throw std::runtime_error("Invalid native game content location");
}
}

GameContent GameContent::load(const fs::path& manifest)
{
    GameContent output;
    const auto bytes = assets::read_file(manifest, 64ull << 20);
    output.sha256 = modules::sha256(bytes);
    const auto doc = Json::parse(bytes);
    if (doc.at("schema_version") != 1) throw std::runtime_error("Unsupported native game format");
    const auto root = asset_root(manifest, doc);
    output.project_id = doc.at("project_id").get<std::string>();
    output.revision = doc.at("revision").get<std::uint64_t>();
    output.values = doc.at("game").at("values");
    output.bindings = doc.at("bindings");

    const std::array definitions{modules::RegisterModule_maha_dassets(), modules::RegisterModule_maha_danimation()};
    modules::ModuleHost host(definitions);
    const std::array<std::string, 2> order{"maha.assets", "maha.animation"};
    if (!host.start(order)) throw std::runtime_error("Cannot start scene asset services");
    AssetRenderSession session(root, host);
    const auto& keys = doc.at("assets");
    std::map<std::string, bool> ready;
    const auto authoring = checked(world::AuthoringWorld::from_json(doc.at("scene"), [&](kernel::Uuid id) {
        const auto text = id.str();
        auto [entry, inserted] = ready.try_emplace(text, false);
        if (inserted) {
            const auto record = Json::parse(assets::read_file(root / ".maha/assets/records" / (text + ".json"),
                                                               assets::max_ready_bytes));
            entry->second = record.at("key") == keys.at(text) && session.ensure_loaded(id);
        }
        return entry->second;
    }));
    auto play = authoring.create_play_world();
    auto& environment = output.environment;
    environment = checked(play->capture(0, output.revision, 1.0));
    session.append_mesh_draws(environment);
    if (output.bindings.at("render.style").get<std::string>() == toon::module_id)
        environment.lighting = checked(toon::configure({{"toon", doc.at("toon")}}));

    struct Node {
        std::string mesh;
        std::vector<Node*> children;
        std::optional<std::size_t> owner;
        bool bound{};
    };
    std::map<std::string, Node> nodes;
    const auto scene = authoring.to_json();
    for (const auto& entity : scene.at("entities")) {
        auto& node = nodes[entity.at("id").get_ref<const std::string&>()];
        if (!entity.at("parent").is_null())
            nodes[entity.at("parent").get_ref<const std::string&>()].children.push_back(&node);
        const auto& components = entity.at("components");
        if (components.contains("mesh_renderer"))
            node.mesh = components.at("mesh_renderer").at("asset_id").get<std::string>();
    }
    std::vector<Node*> pending;
    std::vector<kernel::Mat4> inverses;
    for (const auto& [role, info] : doc.at("game").at("roles").items()) {
        const auto text = info.at("entity").get<std::string>();
        const auto found = nodes.find(text);
        if (found == nodes.end() || found->second.mesh.empty()) {
            if (info.at("required") == true) throw std::runtime_error("Missing game object: " + role);
            continue;
        }
        auto& node = found->second;
        if (node.bound) throw std::runtime_error("Duplicate game binding");
        node.bound = true;
        node.owner = output.roles.size();
        pending.push_back(&node);
        const auto id = checked(kernel::Uuid::parse(text));
        const auto world = checked(play->world_transform(checked(play->resolve(id))));
        inverses.push_back(checked(kernel::inverse(world)));
        output.roles.push_back({role, world, {}, keys.contains(node.mesh) && keys.at(node.mesh) == info.at("original_key"), {}});
    }
    // Seed all roles first so a nested role always owns its own subtree.
    for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto* parent = pending[i];
        for (auto* child : parent->children) {
            if (child->bound) continue;
            child->owner = parent->owner;
            pending.push_back(child);
        }
    }
    std::erase_if(environment.mesh_draws, [&](const contracts::RenderMeshDraw& draw) {
        if (!draw.entity) return false;
        const auto& node = nodes.at(draw.entity->str());
        if (!node.owner) return false;
        auto& role = output.roles.at(*node.owner);
        auto& item = (node.bound ? role.parts : role.children.mesh_draws).emplace_back(draw);
        item.world = item.world * inverses.at(*node.owner);
        return true;
    });
    std::erase_if(environment.draws, [&](const contracts::DrawInstance& draw) {
        if (!draw.entity) return false;
        const auto& node = nodes.at(draw.entity->str());
        if (!node.owner || node.bound) return false;
        auto& item = output.roles.at(*node.owner).children.draws.emplace_back(draw);
        item.world = item.world * inverses.at(*node.owner);
        return true;
    });
    for (const auto& binding : output.roles)
        if (binding.parts.empty()) throw std::runtime_error("A game role requires a mesh asset: " + binding.role);
    return output;
}

void GameContent::report(const fs::path& file, std::string_view adapter, bool software,
                         std::uint64_t submitted_frames, std::size_t errors) const
{
    Json report{{"project_id", project_id}, {"revision", revision}, {"content_sha256", sha256},
                {"submitted_frames", submitted_frames}, {"software_adapter", software},
                {"errors", errors}, {"adapter", adapter}, {"roles", roles.size()},
                {"scene_draws", environment.draws.size() + environment.mesh_draws.size()}};
    std::ofstream out(file, std::ios::binary);
    if (!(out << report.dump() << '\n').flush()) throw std::runtime_error("Cannot write game report");
}
}
