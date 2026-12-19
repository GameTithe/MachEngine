#include "engine/world/world.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <numbers>
#include <set>
#include <system_error>
#include <utility>

namespace maha::world {
namespace {

using Json = nlohmann::json;
using kernel::Diagnostic;
using kernel::Mat4;
using kernel::Result;
using UuidKey = std::array<std::uint8_t, 16>;
namespace physics = contracts::physics;
namespace motor = contracts::movement;

constexpr std::array<std::string_view, 5> layer_names{
    "WorldStatic", "WorldDynamic", "Character", "Hurtbox", "Trigger"};

struct SceneValidation {
    Diagnostic diagnostic;
};

[[noreturn]] void reject(std::string code, std::string message, std::string path)
{
    throw SceneValidation{{std::move(code), std::move(message), std::move(path)}};
}

std::string path_text(const std::filesystem::path& path)
{
    const auto bytes = path.generic_u8string();
    return {bytes.begin(), bytes.end()};
}

void fields(const Json& object, std::string_view path, std::initializer_list<std::string_view> allowed)
{
    if (!object.is_object()) reject("E_SCENE_FORMAT", "Expected an object", std::string(path));
    for (const auto& [key, unused] : object.items()) {
        if (std::ranges::find(allowed, key) == allowed.end()) {
            reject("E_SCENE_FORMAT", "Unknown scene field", std::string(path) + "/" + key);
        }
    }
}

const Json& required(const Json& object, std::string_view key, std::string_view path)
{
    const auto entry = object.find(key);
    if (entry == object.end()) {
        reject("E_SCENE_FORMAT", "Missing scene field", std::string(path) + "/" + std::string(key));
    }
    return *entry;
}

double number(const Json& value, const std::string& path)
{
    if (!value.is_number()) reject("E_SCENE_FORMAT", "Expected a number", path);
    const double result = value.get<double>();
    if (!std::isfinite(result)) reject("E_SCENE_FORMAT", "Non-finite number", path);
    return result;
}

template<std::size_t Size>
std::array<double, Size> numbers(const Json& values, const std::string& path)
{
    if (!values.is_array() || values.size() != Size) {
        reject("E_SCENE_FORMAT", "Invalid numeric vector length", path);
    }
    std::array<double, Size> result;
    for (std::size_t i = 0; i < Size; ++i) {
        result[i] = number(values[i], path + "/" + std::to_string(i));
    }
    return result;
}

kernel::Vec3 vector3(const Json& values, const std::string& path)
{
    const auto points = numbers<3>(values, path);
    return {points[0], points[1], points[2]};
}

Json vector_json(kernel::Vec3 point)
{
    return Json::array({point.x, point.y, point.z});
}

kernel::Uuid uuid(const Json& value, const std::string& path)
{
    if (!value.is_string()) reject("E_SCENE_FORMAT", "Expected a UUID", path);
    auto id = kernel::Uuid::parse(value.get_ref<const std::string&>());
    if (!id) reject(id.error().code, id.error().message, path);
    return *id;
}

Result<Mat4> view_projection(const SceneCamera& camera, double aspect)
{
    const auto view = kernel::look_to_lh(camera.eye, camera.direction, camera.up);
    if (!view) return std::unexpected(view.error());
    const auto projection = kernel::perspective_lh(
        kernel::radians_from_degrees(camera.fov_degrees), aspect, camera.near_plane, camera.far_plane);
    if (!projection) return std::unexpected(projection.error());

    auto combined = *view * *projection;
    for (const auto& row : combined.rows) {
        if (!std::ranges::all_of(row, [](auto value) { return std::isfinite(value); })) {
            return std::unexpected(Diagnostic{"E_MATH", "Non-finite scene view projection", "/camera"});
        }
    }
    return combined;
}

SceneCamera parse_camera(const Json& input)
{
    const std::string path{"/camera"};
    fields(input, path, {"eye", "direction", "up", "fov_degrees", "near", "far"});
    SceneCamera result{
        vector3(required(input, "eye", path), path + "/eye"),
        vector3(required(input, "direction", path), path + "/direction"),
        vector3(required(input, "up", path), path + "/up"),
        number(required(input, "fov_degrees", path), path + "/fov_degrees"),
        number(required(input, "near", path), path + "/near"),
        number(required(input, "far", path), path + "/far"),
    };
    if (const auto checked = view_projection(result, 1.0); !checked) {
        reject(checked.error().code, checked.error().message, path);
    }
    return result;
}

kernel::Transform parse_transform(const Json& input, const std::string& path)
{
    fields(input, path, {"translation", "rotation", "scale"});
    const auto rotation = numbers<4>(required(input, "rotation", path), path + "/rotation");
    return {
        vector3(required(input, "translation", path), path + "/translation"),
        {rotation[0], rotation[1], rotation[2], rotation[3]},
        vector3(required(input, "scale", path), path + "/scale"),
    };
}

MeshRenderer parse_mesh(const Json& input, const std::string& path, const AssetResolver& resolve)
{
    fields(input, path, {"asset_id", "color"});
    const auto& id = required(input, "asset_id", path);
    if (!id.is_string()) reject("E_SCENE_FORMAT", "Expected an asset ID", path + "/asset_id");
    auto asset = AssetId::parse(id.get_ref<const std::string&>(), resolve);
    if (!asset) reject(asset.error().code, asset.error().message, path + "/asset_id");
    const auto color = numbers<4>(required(input, "color", path), path + "/color");
    if (!std::ranges::all_of(color, [](double channel) { return channel >= 0 && channel <= 1; })) {
        reject("E_SCENE_FORMAT", "Color channels must be in [0, 1]", path + "/color");
    }
    return {std::move(*asset), color};
}

physics::Collider parse_collider(const Json& input, const std::string& path)
{
    const auto& layer = required(input, "layer", path);
    const auto found = layer.is_string() ? std::ranges::find(layer_names, layer.get_ref<const std::string&>())
                                         : layer_names.end();
    if (found == layer_names.end()) reject("E_PHYSICS_LAYER", "Unknown collider layer", path + "/layer");

    const auto& trigger = required(input, "is_trigger", path);
    if (!trigger.is_boolean()) reject("E_SCENE_FORMAT", "Expected a boolean", path + "/is_trigger");
    const auto offset = vector3(required(input, "local_offset", path), path + "/local_offset");
    const auto& shape = required(input, "shape", path);
    physics::Shape geometry;
    if (shape == "box") {
        fields(input, path, {"layer", "local_offset", "is_trigger", "shape", "half_extents"});
        geometry = physics::Box{vector3(required(input, "half_extents", path), path + "/half_extents")};
    } else if (shape == "sphere") {
        fields(input, path, {"layer", "local_offset", "is_trigger", "shape", "radius"});
        geometry = physics::Sphere{number(required(input, "radius", path), path + "/radius")};
    } else if (shape == "capsule") {
        fields(input, path, {"layer", "local_offset", "is_trigger", "shape", "radius", "total_height"});
        geometry = physics::Capsule{number(required(input, "radius", path), path + "/radius"),
            number(required(input, "total_height", path), path + "/total_height")};
    } else {
        reject("E_PHYSICS_SHAPE", "Unsupported collider shape", path + "/shape");
    }
    return {static_cast<physics::Layer>(found - layer_names.begin()), offset, trigger.get<bool>(), geometry};
}

Json collider_json(const physics::Collider& collider)
{
    Json result{{"layer", layer_names.at(static_cast<std::size_t>(collider.layer))},
        {"local_offset", vector_json(collider.local_offset)}, {"is_trigger", collider.is_trigger}};
    if (const auto* box = std::get_if<physics::Box>(&collider.shape)) {
        result["shape"] = "box";
        result["half_extents"] = vector_json(box->half_extents);
    } else if (const auto* sphere = std::get_if<physics::Sphere>(&collider.shape)) {
        result["shape"] = "sphere";
        result["radius"] = sphere->radius;
    } else {
        const auto& capsule = std::get<physics::Capsule>(collider.shape);
        result["shape"] = "capsule";
        result["radius"] = capsule.radius;
        result["total_height"] = capsule.total_height;
    }
    return result;
}

motor::MotorSettings parse_motor(const Json& input, const std::string& path)
{
    fields(input, path, {"max_slope_radians", "step_height", "ground_snap_distance"});
    motor::MotorSettings result;
    if (const auto value = input.find("max_slope_radians"); value != input.end()) {
        result.max_slope_radians = number(*value, path + "/max_slope_radians");
    }
    if (const auto value = input.find("step_height"); value != input.end()) {
        result.step_height = number(*value, path + "/step_height");
    }
    if (const auto value = input.find("ground_snap_distance"); value != input.end()) {
        result.ground_snap_distance = number(*value, path + "/ground_snap_distance");
    }
    if (result.max_slope_radians <= 0 || result.max_slope_radians >= std::numbers::pi / 2
        || result.step_height < 0 || result.ground_snap_distance < 0) {
        reject("E_CHARACTER_CONFIG", "Invalid CharacterMotor slope, step or floor snap", path);
    }
    return result;
}

SceneEntity parse_entity(const Json& value, const std::string& path, const AssetResolver& resolve)
{
    fields(value, path, {"id", "parent", "components", "name"});
    std::string name;
    if (const auto entry = value.find("name"); entry != value.end()) {
        if (entry->is_string()) name = entry->get<std::string>();
        if (name.find_first_not_of(' ') == std::string::npos ||
            std::ranges::any_of(name, [](unsigned char c) { return c < 32 || c == 127; }) ||
            std::ranges::count_if(name, [](unsigned char c) { return (c & 0xc0) != 0x80; }) > 80) {
            reject("E_ENTITY_NAME", "Enter a visible name up to 80 characters", path + "/name");
        }
    }
    auto id = uuid(required(value, "id", path), path + "/id");
    std::optional<kernel::Uuid> parent;
    if (const auto entry = value.find("parent"); entry != value.end() && !entry->is_null()) {
        parent = uuid(*entry, path + "/parent");
    }

    const auto component_path = path + "/components";
    const auto& components = required(value, "components", path);
    fields(components, component_path, {"transform", "mesh_renderer", "collider", "character_motor"});
    auto transform = parse_transform(required(components, "transform", component_path), component_path + "/transform");
    std::optional<MeshRenderer> mesh;
    if (const auto entry = components.find("mesh_renderer"); entry != components.end()) {
        mesh = parse_mesh(*entry, component_path + "/mesh_renderer", resolve);
    }
    std::optional<physics::Collider> collider;
    if (const auto entry = components.find("collider"); entry != components.end()) {
        collider = parse_collider(*entry, component_path + "/collider");
    }
    std::optional<motor::MotorSettings> character_motor;
    if (const auto entry = components.find("character_motor"); entry != components.end()) {
        character_motor = parse_motor(*entry, component_path + "/character_motor");
    }
    return {id, parent, transform, std::move(mesh), std::move(collider), character_motor, std::move(name)};
}

Result<std::vector<Mat4>> matrices(std::span<const SceneEntity> entities)
{
    std::map<UuidKey, std::size_t> indices;
    for (std::size_t i = 0; i < entities.size(); ++i) {
        if (!indices.emplace(entities[i].id.bytes, i).second) {
            return std::unexpected(Diagnostic{
                "E_SCENE_DUPLICATE", "Entity UUID is declared more than once", "/entities/" + std::to_string(i) + "/id"});
        }
    }
    std::vector<kernel::TransformNode> nodes;
    nodes.reserve(entities.size());
    for (const auto& entity : entities) {
        std::optional<std::size_t> parent_index;
        if (entity.parent) {
            const auto parent = indices.find(entity.parent->bytes);
            if (parent == indices.end()) {
                return std::unexpected(Diagnostic{"E_PARENT", "Unknown parent UUID", entity.id.str()});
            }
            parent_index = parent->second;
        }
        nodes.push_back({entity.transform, parent_index});
    }
    auto transformed = kernel::world_matrices(nodes);
    if (!transformed) transformed.error().path.insert(0, "/entities/");
    return transformed;
}

Json entity_json(const SceneEntity& entity)
{
    const auto& transform = entity.transform;
    Json components{{"transform", {
        {"translation", vector_json(transform.translation)},
        {"rotation", Json::array({transform.rotation.x, transform.rotation.y, transform.rotation.z, transform.rotation.w})},
        {"scale", vector_json(transform.scale)},
    }}};
    if (entity.mesh_renderer) {
        components["mesh_renderer"] = {
            {"asset_id", entity.mesh_renderer->mesh.value()}, {"color", entity.mesh_renderer->color},
        };
    }
    if (entity.collider) components["collider"] = collider_json(*entity.collider);
    if (const auto& settings = entity.character_motor) {
        components["character_motor"] = {{"max_slope_radians", settings->max_slope_radians},
            {"step_height", settings->step_height}, {"ground_snap_distance", settings->ground_snap_distance}};
    }
    Json result{
        {"id", entity.id.str()}, {"parent", entity.parent ? Json(entity.parent->str()) : Json(nullptr)},
        {"components", std::move(components)},
    };
    if (!entity.name.empty()) result["name"] = entity.name;
    return result;
}

std::vector<SceneEntity>::const_iterator by_uuid(const std::vector<SceneEntity>& entities, const kernel::Uuid& id)
{
    return std::ranges::lower_bound(entities, id.bytes, {}, [](const SceneEntity& entity) { return entity.id.bytes; });
}

std::set<UuidKey> motor_transforms(const std::vector<SceneEntity>& entities)
{
    std::set<UuidKey> result;
    for (auto entity = entities.cbegin(); entity != entities.cend(); ++entity) {
        if (!entity->character_motor) continue;
        for (auto current = entity;; current = by_uuid(entities, *current->parent)) {
            if (!result.insert(current->id.bytes).second || !current->parent) break;
        }
    }
    return result;
}

}

Result<AuthoringWorld> AuthoringWorld::from_json(const Json& document, const AssetResolver& resolve)
{
    try {
        fields(document, "", {"schema_version", "camera", "entities"});
        const auto& schema = required(document, "schema_version", "");
        if (!schema.is_number_integer() || schema != 1) {
            reject("E_SCENE_VERSION", "Unsupported scene schema", "/schema_version");
        }
        AuthoringWorld scene;
        scene.camera_ = parse_camera(required(document, "camera", ""));
        const auto& entities = required(document, "entities", "");
        if (!entities.is_array()) reject("E_SCENE_FORMAT", "Expected an entity array", "/entities");
        scene.entities_.reserve(entities.size());
        for (std::size_t i = 0; i < entities.size(); ++i) {
            scene.entities_.push_back(parse_entity(entities[i], "/entities/" + std::to_string(i), resolve));
        }
        if (auto checked = matrices(scene.entities_); !checked) return std::unexpected(checked.error());

        std::ranges::sort(scene.entities_, {}, [](const SceneEntity& entity) { return entity.id.bytes; });
        return scene;
    } catch (const SceneValidation& e) {
        return std::unexpected(e.diagnostic);
    }
}

Result<AuthoringWorld> AuthoringWorld::load(const std::filesystem::path& path, const AssetResolver& resolve)
{
    std::ifstream file(path, std::ios::binary);
    const auto source = path_text(path);
    if (!file) return std::unexpected(Diagnostic{"E_SCENE_IO", "Cannot open scene", source});
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    if (file.bad()) return std::unexpected(Diagnostic{"E_SCENE_IO", "Cannot read scene", source});
    if (text.find(char{}) != std::string::npos) {
        return std::unexpected(Diagnostic{"E_SCENE_FORMAT", "NUL byte in scene", source});
    }
    try {
        std::vector<std::set<std::string>> keys;
        auto parsed = Json::parse(text, [&](int, Json::parse_event_t event, const Json& data) {
            if (event == Json::parse_event_t::object_start) keys.emplace_back();
            if (event == Json::parse_event_t::object_end) keys.pop_back();
            if (event == Json::parse_event_t::key && !keys.back().insert(data.get_ref<const std::string&>()).second) {
                reject("E_SCENE_DUPLICATE", "Duplicate JSON field", data.get<std::string>());
            }
            return true;
        });
        auto scene = from_json(parsed, resolve);
        if (!scene) scene.error().path = source + "#" + scene.error().path;
        return scene;
    } catch (const SceneValidation& e) {
        return std::unexpected(Diagnostic{e.diagnostic.code, e.diagnostic.message, source + "#" + e.diagnostic.path});
    } catch (const Json::exception& e) {
        return std::unexpected(Diagnostic{"E_SCENE_FORMAT", e.what(), source});
    }
}

Json AuthoringWorld::to_json() const
{
    Json entities = Json::array();
    for (const auto& entity : entities_) entities.push_back(entity_json(entity));
    return Json{{"schema_version", 1}, {"camera", {
        {"eye", vector_json(camera_.eye)}, {"direction", vector_json(camera_.direction)}, {"up", vector_json(camera_.up)},
        {"fov_degrees", camera_.fov_degrees}, {"near", camera_.near_plane}, {"far", camera_.far_plane},
    }}, {"entities", std::move(entities)}};
}

Result<void> AuthoringWorld::save(const std::filesystem::path& path) const
{
    auto temporary = path;
    temporary += ".tmp-" + kernel::Uuid::generate().str();
    const auto bytes = to_json().dump(2);
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    if (file) {
        file << bytes << '\n';
        file.close();
    }
    std::error_code error;
    if (file) {
        std::filesystem::rename(temporary, path, error);
        if (!error) return {};
    }
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    return std::unexpected(Diagnostic{
        "E_SCENE_IO", error ? error.message() : "Cannot write scene", path_text(path)});
}

std::unique_ptr<PlayWorld> AuthoringWorld::create_play_world() const
{
    return std::unique_ptr<PlayWorld>(new PlayWorld(*this));
}

bool AuthoringWorld::has_colliders() const
{
    return std::ranges::any_of(entities_, [](const auto& entity) { return entity.collider.has_value(); });
}

bool AuthoringWorld::has_character_motors() const
{
    return std::ranges::any_of(entities_, [](const auto& entity) { return entity.character_motor.has_value(); });
}

Result<std::vector<motor::AuthoredMotor>> AuthoringWorld::character_motors() const
{
    const auto transforms = matrices(entities_);
    if (!transforms) return std::unexpected(transforms.error());
    std::vector<motor::AuthoredMotor> result;
    for (std::size_t index = 0; index < entities_.size(); ++index) {
        const auto& entity = entities_[index];
        const bool character_layer = entity.collider && entity.collider->layer == physics::Layer::character;
        if (!entity.character_motor && !character_layer) continue;
        const auto* capsule = character_layer ? std::get_if<physics::Capsule>(&entity.collider->shape) : nullptr;
        if (!entity.character_motor || !capsule || entity.collider->is_trigger || capsule->radius <= 0
            || capsule->total_height < 2 * capsule->radius) {
            return std::unexpected(Diagnostic{"E_CHARACTER_CONFIG",
                "A CharacterMotor requires a blocking Character capsule on the same Entity", entity.id.str()});
        }
        const auto offset = entity.collider->local_offset;
        const auto& up = (*transforms)[index].rows[2];
        constexpr double tolerance = 1e-9;
        if (std::abs(offset.x) > tolerance || std::abs(offset.y) > tolerance
            || std::abs(offset.z - capsule->total_height / 2) > tolerance
            || std::abs(up[0]) > tolerance || std::abs(up[1]) > tolerance || std::abs(up[2] - 1) > tolerance) {
            return std::unexpected(Diagnostic{"E_CHARACTER_CONFIG",
                "A Character capsule must stand upright with its center half a height above the foot", entity.id.str()});
        }
        result.push_back({entity.id, *entity.character_motor, capsule->radius, capsule->total_height});
    }
    return result;
}

Result<std::vector<physics::AuthoredBody>> AuthoringWorld::collider_bodies() const
{
    const auto transforms = matrices(entities_);
    if (!transforms) return std::unexpected(transforms.error());
    std::vector<physics::AuthoredBody> result;
    for (std::size_t index = 0; index < entities_.size(); ++index) {
        const auto& entity = entities_[index];
        if (!entity.collider) continue;

        auto owner = entity.id;
        const bool needs_owner = entity.collider->layer == physics::Layer::hurtbox;
        for (auto current = entities_.begin() + index;; current = by_uuid(entities_, *current->parent)) {
            const auto scale = current->transform.scale;
            if (scale.x != 1 || scale.y != 1 || scale.z != 1) {
                return std::unexpected(Diagnostic{"E_PHYSICS_SCALE", "Collider and its parents require unit scale",
                    current->id.str()});
            }
            if (needs_owner && owner == entity.id && current->collider
                && current->collider->layer == physics::Layer::character) {
                owner = current->id;
            }
            if (!current->parent) break;
        }
        if (needs_owner && owner == entity.id) {
            return std::unexpected(Diagnostic{"E_PHYSICS_OWNER", "Hurtbox requires a Character collider ancestor",
                entity.id.str()});
        }
        result.push_back({entity.id, owner, (*transforms)[index], *entity.collider});
    }
    return result;
}

struct PlayWorld::State {
    kernel::HandlePool handles;
    std::map<UuidKey, kernel::Handle> by_id;
    std::map<std::uint32_t, kernel::Uuid> by_index;
    SceneCamera camera;
    std::vector<SceneEntity> entities;
    std::vector<Mat4> world_transforms;
    std::set<UuidKey> motor_owned_transforms;
    std::uint64_t transform_revision{};
};

PlayWorld::PlayWorld(const AuthoringWorld& authoring)
    : state_(std::make_unique<State>())
{
    state_->camera = authoring.camera_;
    state_->entities = authoring.entities_;
    state_->world_transforms = matrices(state_->entities).value();
    state_->motor_owned_transforms = motor_transforms(state_->entities);
    for (const auto& entity : state_->entities) {
        auto handle = state_->handles.create();
        state_->by_id.emplace(entity.id.bytes, handle);
        state_->by_index.emplace(handle.index, entity.id);
    }
}

PlayWorld::~PlayWorld() = default;

Result<kernel::Handle> PlayWorld::resolve(const kernel::Uuid& id) const
{
    const auto found = state_->by_id.find(id.bytes);
    if (found == state_->by_id.end()) {
        return std::unexpected(Diagnostic{"E_ENTITY_MISSING", "Entity UUID is not live", id.str()});
    }
    return found->second;
}

Result<kernel::Vec3> PlayWorld::position(kernel::Handle entity) const
{
    if (auto checked = state_->handles.validate(entity); !checked) return std::unexpected(checked.error());
    return by_uuid(state_->entities, state_->by_index.at(entity.index))->transform.translation;
}

Result<Mat4> PlayWorld::world_transform(kernel::Handle entity) const
{
    if (auto checked = state_->handles.validate(entity); !checked) return std::unexpected(checked.error());
    const auto found = by_uuid(state_->entities, state_->by_index.at(entity.index));
    return state_->world_transforms[found - state_->entities.cbegin()];
}

std::uint64_t PlayWorld::epoch() const { return state_->handles.epoch(); }
std::uint64_t PlayWorld::transform_revision() const { return state_->transform_revision; }

Result<void> PlayWorld::destroy(kernel::Handle entity)
{
    if (auto checked = state_->handles.validate(entity); !checked) return checked;
    const auto id = state_->by_index.at(entity.index);
    if (state_->motor_owned_transforms.contains(id.bytes)) {
        return std::unexpected(Diagnostic{"E_CHARACTER_OWNER", "Remove the Character through its motor session", id.str()});
    }
    if (std::ranges::any_of(state_->entities, [&](const SceneEntity& child) { return child.parent == id; })) {
        return std::unexpected(Diagnostic{"E_PARENT", "Evict child entities before deleting their parent", id.str()});
    }
    if (auto checked = state_->handles.destroy(entity); !checked) return checked;
    const auto found = by_uuid(state_->entities, id);
    state_->world_transforms.erase(state_->world_transforms.cbegin() + (found - state_->entities.cbegin()));
    state_->entities.erase(found);
    state_->by_index.erase(entity.index);
    state_->by_id.erase(id.bytes);
    ++state_->transform_revision;
    return {};
}

Result<void> PlayWorld::apply(std::span<const Mutation> mutations)
{
    if (mutations.empty()) return {};
    auto entities = state_->entities;
    std::vector<kernel::Uuid> spawned;
    for (const auto& operation : mutations) {
        if (const auto* move = std::get_if<Move>(&operation)) {
            if (auto valid = state_->handles.validate(move->entity); !valid) return valid;
            const auto& id = state_->by_index.at(move->entity.index);
            if (state_->motor_owned_transforms.contains(id.bytes)) {
                return std::unexpected(Diagnostic{"E_CHARACTER_OWNER", "CharacterMotor owns this transform", id.str()});
            }
            const auto offset = by_uuid(entities, id) - entities.cbegin();
            auto& p = entities[offset].transform.translation;
            p = {p.x + move->delta.x, p.y + move->delta.y, p.z + move->delta.z};
        } else {
            const auto& spawn = std::get<Spawn>(operation);
            const auto next = by_uuid(entities, spawn.id);
            if (next != entities.end() && next->id == spawn.id) {
                return std::unexpected(Diagnostic{"E_SCENE_DUPLICATE", "Spawn UUID is already present", spawn.id.str()});
            }
            entities.insert(next, SceneEntity{spawn.id, {}, {spawn.position}, {}, {}, {}});
            spawned.push_back(spawn.id);
        }
    }
    auto transforms = matrices(entities);
    if (!transforms) return std::unexpected(transforms.error());

    if (!spawned.empty()) {
        auto by_id = state_->by_id;
        auto by_index = state_->by_index;
        std::vector<kernel::Handle> allocated;
        allocated.reserve(spawned.size());
        try {
            for (const auto& id : spawned) {
                const auto handle = state_->handles.create();
                allocated.push_back(handle);
                by_id.emplace(id.bytes, handle);
                by_index.emplace(handle.index, id);
            }
        } catch (const std::exception&) {
            for (const auto allocated_handle : allocated) {
                (void)state_->handles.destroy(allocated_handle);
            }
            return std::unexpected(Diagnostic{"E_ENTITY_RESOURCE", "Cannot allocate spawned entity handles", {}});
        }
        state_->by_id.swap(by_id);
        state_->by_index.swap(by_index);
    }
    state_->entities.swap(entities);
    state_->world_transforms.swap(*transforms);
    ++state_->transform_revision;
    return {};
}

Result<void> PlayWorld::commit_character_feet(std::span<const motor::CharacterState> characters)
{
    if (characters.empty()) return {};
    auto entities = state_->entities;
    std::map<UuidKey, kernel::Vec3> feet;
    for (const auto& character : characters) {
        if (auto valid = state_->handles.validate(character.entity); !valid) return valid;
        const auto& id = state_->by_index.at(character.entity.index);
        if (!by_uuid(entities, id)->character_motor || !feet.emplace(id.bytes, character.foot_position).second) {
            return std::unexpected(Diagnostic{"E_CHARACTER_OWNER", "Invalid or duplicate CharacterMotor write", id.str()});
        }
    }

    for (const auto& [id, foot] : feet) {
        const auto entity = by_uuid(entities, kernel::Uuid{id});
        auto local = kernel::Vec4{foot.x, foot.y, foot.z, 1};
        if (entity->parent) {
            const auto parent = by_uuid(entities, *entity->parent);
            auto parent_matrix = state_->world_transforms[parent - entities.cbegin()];
            for (auto current = parent;; current = by_uuid(entities, *current->parent)) {
                if (const auto moved = feet.find(current->id.bytes); moved != feet.end()) {
                    const auto& before = state_->world_transforms[current - entities.cbegin()].rows[3];
                    parent_matrix.rows[3][0] += moved->second.x - before[0];
                    parent_matrix.rows[3][1] += moved->second.y - before[1];
                    parent_matrix.rows[3][2] += moved->second.z - before[2];
                    break;
                }
                if (!current->parent) break;
            }
            const auto inverse = kernel::inverse(parent_matrix);
            if (!inverse) return std::unexpected(inverse.error());
            local = local * *inverse;
        }
        entities[entity - entities.cbegin()].transform.translation = {local.x, local.y, local.z};
    }
    auto transforms = matrices(entities);
    if (!transforms) return std::unexpected(transforms.error());
    state_->entities.swap(entities);
    state_->world_transforms.swap(*transforms);
    ++state_->transform_revision;
    return {};
}

Result<void> PlayWorld::destroy_character(kernel::Handle entity)
{
    if (auto valid = state_->handles.validate(entity); !valid) return valid;
    const auto id = state_->by_index.at(entity.index);
    if (!by_uuid(state_->entities, id)->character_motor) {
        return std::unexpected(Diagnostic{"E_CHARACTER_OWNER", "Entity has no CharacterMotor", id.str()});
    }
    std::vector<SceneEntity> survivors;
    std::vector<kernel::Handle> retired;
    survivors.reserve(state_->entities.size());
    for (auto current = state_->entities.cbegin(); current != state_->entities.cend(); ++current) {
        auto ancestor = current;
        while (ancestor->id != id && ancestor->parent) ancestor = by_uuid(state_->entities, *ancestor->parent);
        if (ancestor->id == id) retired.push_back(state_->by_id.at(current->id.bytes));
        else survivors.push_back(*current);
    }
    auto transforms = matrices(survivors);
    if (!transforms) return std::unexpected(transforms.error());
    auto protected_transforms = motor_transforms(survivors);
    for (const auto handle : retired) {
        if (auto valid = state_->handles.destroy(handle); !valid) return valid;
        state_->by_id.erase(state_->by_index.at(handle.index).bytes);
        state_->by_index.erase(handle.index);
    }
    state_->entities.swap(survivors);
    state_->world_transforms.swap(*transforms);
    state_->motor_owned_transforms.swap(protected_transforms);
    ++state_->transform_revision;
    return {};
}

Result<contracts::RenderSnapshot> PlayWorld::capture(
    std::uint64_t tick, std::uint64_t project_revision, double aspect) const
{
    auto projection = view_projection(state_->camera, aspect);
    if (!projection) return std::unexpected(projection.error());

    contracts::RenderSnapshot result{
        .view_projection = *projection,
        .tick = tick,
        .world_epoch = state_->handles.epoch(),
        .project_revision = project_revision,
    };
    result.lighting.eye_m = state_->camera.eye;
    result.draws.reserve(state_->entities.size());
    for (std::size_t i = 0; i < state_->entities.size(); ++i) {
        if (const auto& mesh = state_->entities[i].mesh_renderer) {
            const auto& color = mesh->color;
            result.draws.push_back({mesh->mesh.value(), state_->world_transforms[i],
                {static_cast<float>(color[0]), static_cast<float>(color[1]),
                 static_cast<float>(color[2]), static_cast<float>(color[3])}, state_->entities[i].id});
        }
    }
    return result;
}

Json PlayWorld::state(std::uint64_t tick, std::uint64_t project_revision) const
{
    Json entities = Json::array();
    for (const auto& entity : state_->entities) {
        entities.push_back({{"id", entity.id.str()}, {"position", vector_json(entity.transform.translation)}});
    }
    return Json{{"tick", tick}, {"world_epoch", state_->handles.epoch()},
        {"project_revision", project_revision}, {"entities", std::move(entities)}};
}

}
