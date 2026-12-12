#include "engine/world/world.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

void check(bool value, std::string_view reason)
{
    if (!value) throw std::runtime_error(std::string(reason));
}

std::string read_bytes(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    check(static_cast<bool>(input), "expected test file");
    return {std::istreambuf_iterator<char>(input), {}};
}

struct SceneScratch {
    fs::path directory = fs::current_path() / ("world-" + maha::kernel::Uuid::generate().str());
    fs::path first = directory / "first.json";
    fs::path second = directory / "second.json";
    fs::path duplicate_json = directory / "duplicate.json";

    SceneScratch()
    {
        check(fs::create_directory(directory), "could not create world test directory");
    }

    ~SceneScratch()
    {
        std::error_code ignored;
        fs::remove(duplicate_json, ignored);
        fs::remove(second, ignored);
        fs::remove(first, ignored);
        fs::remove(directory, ignored);
    }
};

}

int main(int argc, char** argv)
{
    using namespace maha;
    using namespace maha::world;

    try {
        check(argc == 2, "required scene fixture path");
        auto authored = AuthoringWorld::load(argv[1]);
        check(authored.has_value(), authored ? "" : authored.error().message);
        SceneScratch scratch;
        check(authored->save(scratch.first).has_value(), "could not save scene");
        const auto saved = read_bytes(scratch.first);
        const auto reloaded = AuthoringWorld::load(scratch.first);
        check(reloaded && reloaded->to_json() == authored->to_json(), "scene did not round trip");
        check(reloaded->save(scratch.second).has_value(), "could not save round-tripped scene");
        check(read_bytes(scratch.second) == saved, "canonical scene bytes changed");
        check(authored->save(scratch.first).has_value(), "could not atomically replace existing scene");

        const auto cube_id = kernel::Uuid::parse("10000000-0000-4000-8000-000000000001").value();
        const auto triangle_id = kernel::Uuid::parse("10000000-0000-4000-8000-000000000002").value();
        const auto new_id = kernel::Uuid::parse("10000000-0000-4000-8000-000000000003").value();
        const auto asset = AssetId::parse(contracts::cube_mesh);
        check(asset && asset->primitive_mesh()->vertices.size() == 8 && asset->primitive_mesh()->indices.size() == 36,
            "cube did not resolve to indexed CPU mesh");
        check(!AssetId::parse("builtin.missing"), "unknown primitive resolved");

        auto play = authored->create_play_world();
        auto isolated = authored->create_play_world();
        const auto cube = play->resolve(cube_id).value();
        const auto triangle = play->resolve(triangle_id).value();
        check(!isolated->position(cube), "copy accepted handle from a different world");
        const auto untouched = play->capture(0, 3, 16.0 / 9);
        check(untouched && untouched->tick == 0 && untouched->world_epoch == cube.epoch
              && untouched->project_revision == 3 && untouched->draws.size() == 2,
            "render snapshot identity, tick or instance count was wrong");
        check(untouched->draws[0].mesh == contracts::cube_mesh
              && untouched->draws[1].mesh == contracts::triangle_mesh, "render snapshot lost asset IDs");
        check(!play->capture(0, 3, 0), "invalid camera aspect ratio was accepted");

        const std::array rejected{Mutation{Move{cube, {0, 5, 0}}}, Mutation{Spawn{triangle_id, {}}}};
        check(!play->apply(rejected) && play->position(cube)->y == -0.75, "failed spawn leaked movement");
        const std::array nonfinite{Mutation{Spawn{new_id, {}}},
            Mutation{Move{cube, {std::numeric_limits<double>::infinity(), 0, 0}}}};
        check(!play->apply(nonfinite) && !play->resolve(new_id), "invalid movement leaked spawn");

        const std::array moved{Mutation{Move{cube, {0, 0.5, 0}}}, Mutation{Spawn{new_id, {2, 0, 0}}}};
        check(play->apply(moved).has_value() && play->position(cube)->y == -0.25, "valid movement failed");
        check(play->position(play->resolve(new_id).value())->x == 2, "valid spawn failed");
        const auto snapshot = play->state(60, 3);
        check(snapshot["entities"][0]["position"][1] == -0.25, "play state snapshot missed movement");
        std::ofstream evidence("world-state.json", std::ios::binary | std::ios::trunc);
        evidence << snapshot.dump(2) << '\n';
        evidence.close();
        check(evidence.good(), "could not write play state snapshot");
        check(play->capture(60, 3, 1)->draws[0].world.rows[3][1] == -0.25, "render snapshot missed movement");
        check(read_bytes(scratch.first) == saved && authored->to_json() == reloaded->to_json(), "play changed authored data");
        check(play->destroy(triangle).has_value(), "live entity could not be destroyed");
        check(!play->position(triangle) && !play->resolve(triangle_id), "destroyed entity was still live");
        const std::array respawned{Mutation{Spawn{triangle_id, {3, 0, 0}}}};
        check(play->apply(respawned).has_value(), "deleted UUID could not be respawned");
        const auto revived = play->resolve(triangle_id).value();
        check(revived.index == triangle.index && revived.generation != triangle.generation
              && !play->position(triangle), "recycled slot failed to invalidate old handle");

        const auto valid = authored->to_json();
        auto broken = valid;
        broken["entities"][0]["components"]["mesh_renderer"]["asset_id"] = "builtin.missing";
        check(!AuthoringWorld::from_json(broken), "bad asset was accepted");
        broken = valid;
        broken["entities"][1]["id"] = cube_id.str();
        check(!AuthoringWorld::from_json(broken), "duplicate entity UUID was accepted");
        broken = valid;
        broken["entities"][1]["parent"] = new_id.str();
        check(!AuthoringWorld::from_json(broken), "missing parent was accepted");
        broken["entities"][1]["parent"] = cube_id.str();
        auto hierarchical = AuthoringWorld::from_json(broken);
        check(hierarchical.has_value(), "valid transform hierarchy was rejected");
        auto hierarchical_play = hierarchical->create_play_world();
        const auto scene = hierarchical_play->capture(0, 0, 1).value();
        const auto child = scene.draws[1].world.rows[3];
        check(child[0] < -0.3 && child[0] > -0.5 && child[1] < 0, "parent matrix did not affect child");
        check(!hierarchical_play->destroy(hierarchical_play->resolve(cube_id).value()),
            "deleted parent left orphaned live child");
        broken["entities"][0]["parent"] = triangle_id.str();
        check(!AuthoringWorld::from_json(broken), "parent cycle was accepted");
        broken = valid;
        broken["entities"][1]["components"]["invisible_future_component"] = true;
        check(!AuthoringWorld::from_json(broken), "unknown component was silently dropped");
        check(read_bytes(scratch.first) == saved, "invalid candidates wrote authored scene");

        {
            std::ofstream duplicated(scratch.duplicate_json, std::ios::binary);
            duplicated << "{\"schema_version\":1,\"schema_version\":1}";
        }
        const auto duplicate = AuthoringWorld::load(scratch.duplicate_json);
        check(!duplicate && duplicate.error().code == "E_SCENE_DUPLICATE", "duplicate JSON field was accepted");

        std::cout << "World/Assets save round trip, scene validation, transform hierarchy, isolated play mutations, "
                     "and render snapshot passed\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
