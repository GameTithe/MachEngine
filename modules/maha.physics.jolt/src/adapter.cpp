#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollidePointResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <Jolt/RegisterTypes.h>

#include "modules/maha.physics.jolt/adapter.hpp"
#include "engine/kernel/fixed_clock.hpp"
#include "engine/modules/module_host.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace maha::physics {
namespace {

using namespace contracts::physics;
using kernel::Diagnostic;
using kernel::Mat4;
using kernel::Result;
using kernel::Vec3;
namespace motor = contracts::movement;

constexpr JPH::uint max_bodies = 4096;
constexpr double unit_tolerance = 1e-6;

std::unexpected<Diagnostic> fail(std::string code, std::string message, std::string path = {})
{
    return std::unexpected(Diagnostic{std::move(code), std::move(message), std::move(path)});
}

double length(Vec3 value) { return std::hypot(value.x, value.y, value.z); }

bool representable(double value)
{
    // Leave room for squared lengths and differences in Jolt's float geometry.
    static const auto limit = std::sqrt(static_cast<double>(std::numeric_limits<float>::max())) / 16;
    return std::abs(value) <= limit;
}

bool representable(Vec3 value)
{
    return representable(value.x) && representable(value.y) && representable(value.z);
}

bool positive_extent(double value) { return representable(value) && static_cast<float>(value) > 0; }

JPH::Vec3 jolt_vector(Vec3 value)
{
    const auto converted = kernel::world_to_gltf(value);
    return {static_cast<float>(converted.x), static_cast<float>(converted.y), static_cast<float>(converted.z)};
}

template<class Vector>
Vec3 world_vector(const Vector& value)
{
    return kernel::gltf_to_world({value.GetX(), value.GetY(), value.GetZ()});
}

Vec3 transform(Vec3 vector, double w, const Mat4& matrix)
{
    const auto v = kernel::Vec4{vector.x, vector.y, vector.z, w} * matrix;
    return {v.x, v.y, v.z};
}

Result<JPH::Quat> body_rotation(const Mat4& matrix)
{
    for (const auto& row : matrix.rows) {
        if (!std::ranges::all_of(row, [](double value) { return representable(value); })) {
            return fail("E_PHYSICS_TRANSFORM", "Collider transform is outside the supported numeric range");
        }
    }
    const auto x = jolt_vector(transform(kernel::gltf_to_world({1, 0, 0}), 0, matrix));
    const auto y = jolt_vector(transform(kernel::gltf_to_world({0, 1, 0}), 0, matrix));
    const auto z = jolt_vector(transform(kernel::gltf_to_world({0, 0, 1}), 0, matrix));
    if (matrix.rows[0][3] != 0 || matrix.rows[1][3] != 0 || matrix.rows[2][3] != 0 || matrix.rows[3][3] != 1
        || std::abs(x.LengthSq() - 1) > unit_tolerance || std::abs(y.LengthSq() - 1) > unit_tolerance
        || std::abs(z.LengthSq() - 1) > unit_tolerance || std::abs(x.Dot(y)) > unit_tolerance
        || std::abs(y.Dot(z)) > unit_tolerance || std::abs(z.Dot(x)) > unit_tolerance
        || std::abs(x.Cross(y).Dot(z) - 1) > unit_tolerance) {
        return fail("E_PHYSICS_SCALE", "Collider transform requires a proper rotation and unit scale");
    }
    // Transform each basis axis to preserve rotations across the handedness change.
    auto rotation = JPH::Mat44::sIdentity();
    rotation.SetAxisX(x);
    rotation.SetAxisY(y);
    rotation.SetAxisZ(z);
    return rotation.GetQuaternion().Normalized();
}

struct BodyPose {
    JPH::Vec3 center;
    JPH::Quat rotation;
};

Result<BodyPose> body_pose(const Mat4& matrix, Vec3 local_offset, const kernel::Uuid& entity)
{
    const auto center = transform(local_offset, 1, matrix);
    if (!representable(local_offset) || !representable(center)) {
        return fail("E_PHYSICS_TRANSFORM", "Collider center or offset is outside the supported numeric range",
            entity.str());
    }
    const auto rotation = body_rotation(matrix);
    if (!rotation) return fail(rotation.error().code, rotation.error().message, entity.str());
    return BodyPose{jolt_vector(center), *rotation};
}

Result<JPH::ShapeRefC> create_shape(const Shape& geometry)
{
    JPH::ShapeSettings::ShapeResult result;
    if (const auto* box = std::get_if<Box>(&geometry)) {
        const auto [x, y, z] = box->half_extents;
        if (!positive_extent(x) || !positive_extent(y) || !positive_extent(z)) {
            return fail("E_PHYSICS_SHAPE", "Box half extents must be finite positive numbers");
        }
        result = JPH::BoxShapeSettings({static_cast<float>(y), static_cast<float>(z), static_cast<float>(x)}, 0)
            .Create();
    } else if (const auto* sphere = std::get_if<Sphere>(&geometry)) {
        if (!positive_extent(sphere->radius)) return fail("E_PHYSICS_SHAPE", "Sphere radius must be positive");
        result = JPH::SphereShapeSettings(static_cast<float>(sphere->radius)).Create();
    } else {
        const auto& capsule = std::get<Capsule>(geometry);
        const auto half_height = capsule.total_height / 2 - capsule.radius;
        if (!positive_extent(capsule.radius) || !representable(capsule.total_height) || half_height < 0) {
            return fail("E_PHYSICS_SHAPE", "Capsule requires a positive radius and a height at least its diameter");
        }
        result = JPH::CapsuleShapeSettings(static_cast<float>(half_height), static_cast<float>(capsule.radius)).Create();
    }
    if (result.HasError()) return fail("E_PHYSICS_SHAPE", result.GetError().c_str());
    return result.Get();
}

class JoltRuntime {
public:
    JoltRuntime()
    {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = &factory_;
        JPH::RegisterTypes();
    }
    ~JoltRuntime()
    {
        JPH::UnregisterTypes();
        JPH::Factory::sInstance = nullptr;
    }
private:
    JPH::Factory factory_;
};

void initialize_jolt()
{
    static const JoltRuntime runtime;
}

enum BroadLayer : JPH::BroadPhaseLayer::Type { fixed, moving, sensor, broad_layer_count };

BroadLayer broad_layer(JPH::ObjectLayer layer)
{
    if (layer == static_cast<JPH::ObjectLayer>(Layer::world_static)) return fixed;
    if (layer == static_cast<JPH::ObjectLayer>(Layer::world_dynamic)) return moving;
    return sensor;
}

class BroadLayers final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return broad_layer_count; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override
    {
        return JPH::BroadPhaseLayer(broad_layer(layer));
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override
    {
        constexpr std::array names{"WorldStatic", "WorldDynamic", "Sensors"};
        return names.at(layer.GetValue());
    }
#endif
};

bool blocking_pair(BroadLayer first, BroadLayer second)
{
    return first != sensor && second != sensor && (first == moving || second == moving);
}

class BroadPairs final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer first, JPH::BroadPhaseLayer second) const override
    {
        return blocking_pair(broad_layer(first), static_cast<BroadLayer>(second.GetValue()));
    }
};

class ObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer first, JPH::ObjectLayer second) const override
    {
        return blocking_pair(broad_layer(first), broad_layer(second));
    }
};

class LayerFilter final : public JPH::ObjectLayerFilter {
public:
    explicit LayerFilter(LayerMask mask) : mask_(mask) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override
    {
        return (mask_ & layer_bit(static_cast<Layer>(layer))) != 0;
    }
private:
    LayerMask mask_;
};

motor::GroundState ground_state(JPH::CharacterVirtual::EGroundState ground)
{
    using Ground = JPH::CharacterVirtual::EGroundState;
    switch (ground) {
    case Ground::OnGround: return motor::GroundState::on_ground;
    case Ground::OnSteepGround: return motor::GroundState::on_steep_ground;
    case Ground::NotSupported: return motor::GroundState::not_supported;
    case Ground::InAir: return motor::GroundState::in_air;
    }
    return motor::GroundState::in_air;
}

}

struct QueryWorld::State {
    struct VirtualCharacter {
        JPH::Ref<JPH::CharacterVirtual> character;
        JPH::CharacterVirtual::ExtendedUpdateSettings update;
        double center_height;
        float radius;
        float step_height;
    };

    struct Body {
        BodyHandle handle;
        JPH::BodyID id;
        kernel::Uuid entity_id;
        kernel::Handle entity;
        kernel::Uuid owner_id;
        kernel::Handle owner;
        Layer layer;
        Vec3 local_offset;
        Mat4 world_transform;
        std::optional<VirtualCharacter> motor;
    };

    class Filter final : public JPH::BodyFilter {
    public:
        Filter(const State& state, std::optional<kernel::Handle> excluded, bool ignore_sensors = false)
            : state_(state), excluded_(excluded), ignore_sensors_(ignore_sensors) {}
        bool ShouldCollide(const JPH::BodyID& id) const override
        {
            const auto& body = state_.by_id(id);
            return body && body->id == id && body->owner != excluded_
                && state_.world.resolve(body->entity_id) == body->entity
                && state_.world.resolve(body->owner_id) == body->owner;
        }
        bool ShouldCollideLocked(const JPH::Body& body) const override
        {
            return !ignore_sensors_ || !body.IsSensor();
        }
    private:
        const State& state_;
        std::optional<kernel::Handle> excluded_;
        bool ignore_sensors_;
    };

    explicit State(const world::PlayWorld& play) : world(play), synced_revision(play.transform_revision())
    {
        system.Init(max_bodies, 0, max_bodies, max_bodies, broad_layers, broad_pairs, object_pairs);
    }

    ~State()
    {
        for (auto& body : bodies) {
            if (body) {
                release_character(*body);
                system.GetBodyInterface().RemoveBody(body->id);
                system.GetBodyInterface().DestroyBody(body->id);
            }
        }
    }

    const std::optional<Body>& by_id(JPH::BodyID id) const { return bodies[id.GetIndex()]; }

    void release_character(Body& body)
    {
        if (!body.motor) return;
        virtual_collisions.Remove(body.motor->character);
        body.motor.reset();
    }

    Result<void> remove_body(BodyHandle body)
    {
        if (auto valid = handles.destroy(body.value); !valid) return valid;
        const auto id = handle_ids[body.value.index];
        auto& interface = system.GetBodyInterface();
        release_character(*bodies[id.GetIndex()]);
        if (bodies[id.GetIndex()]->layer == Layer::world_static) ++static_geometry_revision;
        interface.RemoveBody(id);
        interface.DestroyBody(id);
        bodies[id.GetIndex()].reset();
        return {};
    }

    Result<void> synchronize()
    {
        const auto revision = world.transform_revision();
        if (synced_revision == revision) return {};

        struct Update {
            Body* body;
            Mat4 world_transform;
            BodyPose pose;
        };
        std::vector<Update> pending;
        std::vector<BodyHandle> retired;
        for (auto& body : bodies) {
            if (!body) continue;
            const auto matrix = world.world_transform(body->entity);
            if (!matrix || world.resolve(body->owner_id) != body->owner) {
                retired.push_back(body->handle);
                continue;
            }
            if (body->world_transform.rows == matrix->rows) continue;
            const auto pose = body_pose(*matrix, body->local_offset, body->entity_id);
            if (!pose) return std::unexpected(pose.error());
            pending.push_back({&*body, *matrix, *pose});
        }

        // Publish only after every live collider pose has been validated.
        for (const auto body : retired) {
            if (auto removed = remove_body(body); !removed) return removed;
        }
        for (const auto& change : pending) {
            system.GetBodyInterface().SetPositionAndRotationWhenChanged(change.body->id,
                change.pose.center, change.pose.rotation, JPH::EActivation::DontActivate);
            change.body->world_transform = change.world_transform;
            if (change.body->layer == Layer::world_static) ++static_geometry_revision;
        }
        synced_revision = revision;
        return {};
    }

    Result<void> validate_filter(QueryFilter filter) const
    {
        if (filter.layers == 0 || (filter.layers & ~all_layers) != 0) {
            return fail("E_PHYSICS_LAYER", "Query requires a nonempty, known collider layer mask");
        }
        if (filter.excluded_owner) {
            if (auto owner = world.position(*filter.excluded_owner); !owner) return std::unexpected(owner.error());
        }
        return {};
    }

    JPH::Vec3 limit_step(const Body& body, JPH::Vec3Arg desired, float delta) const
    {
        const auto speed = desired.Length();
        if (speed <= 1.0e-6f) return desired;
        const auto& motor = *body.motor;
        const auto& character = *motor.character;
        const auto direction = desired / speed;
        const auto radius = motor.radius + character.GetCharacterPadding();
        const auto reach = radius + speed * delta;
        const auto height = std::max(motor.step_height, 1.0e-4f) - static_cast<float>(motor.center_height);
        const JPH::RRayCast probe{character.GetPosition() + JPH::Vec3(0, height, 0), direction * reach};
        JPH::RayCastResult hit;
        if (!system.GetNarrowPhaseQuery().CastRay(probe, hit, {}, LayerFilter(camera_layers), Filter(*this, body.owner, true))) {
            return desired;
        }
        const JPH::BodyLockRead contact(system.GetBodyLockInterface(), hit.mBodyID);
        if (!contact.Succeeded()) return desired;
        const auto normal = contact.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, probe.GetPointOnRay(hit.mFraction));
        if (!character.IsSlopeTooSteep(normal)) return desired;

        // Keep the capsule bevel from accumulating lift against a riser above the allowed step.
        const auto wall = JPH::Vec3(normal.GetX(), 0, normal.GetZ()).NormalizedOr(JPH::Vec3::sZero());
        const auto into_wall = -desired.Dot(wall);
        const auto clearance = hit.mFraction * reach * -direction.Dot(wall) - radius;
        return desired + wall * std::max(0.0f, into_wall - std::max(0.0f, clearance) / delta);
    }

    template<class Hits, class Id>
    auto closest(const Hits& hits, Id id) const
    {
        return std::ranges::min_element(hits, {}, [&](const auto& hit) {
            const auto& body = *by_id(id(hit));
            return std::tuple{hit.mFraction, body.owner_id.bytes, body.entity_id.bytes};
        });
    }

    const world::PlayWorld& world;
    std::uint64_t synced_revision;
    std::uint64_t static_geometry_revision{};
    BroadLayers broad_layers;
    BroadPairs broad_pairs;
    ObjectPairs object_pairs;
    JPH::PhysicsSystem system;
    JPH::CharacterVsCharacterCollisionSimple virtual_collisions;
    kernel::HandlePool handles;
    std::array<JPH::BodyID, max_bodies> handle_ids;
    std::array<std::optional<Body>, max_bodies> bodies;
};

QueryWorld::QueryWorld(const world::PlayWorld& world)
{
    initialize_jolt();
    state_ = std::make_unique<State>(world);
}

QueryWorld::~QueryWorld() = default;

Result<BodyHandle> QueryWorld::add(const AuthoredBody& descriptor)
{
    const auto& collider = descriptor.collider;
    const auto path = descriptor.entity.str();
    if (!layer_bit(collider.layer)) return fail("E_PHYSICS_LAYER", "Unknown collider layer", path);
    const bool hurtbox = collider.layer == Layer::hurtbox;
    if (hurtbox == (descriptor.entity == descriptor.owner)) {
        return fail("E_PHYSICS_OWNER", "Only a Hurtbox uses a different damage owner", path);
    }
    const auto entity = state_->world.resolve(descriptor.entity);
    if (!entity) return std::unexpected(entity.error());
    const auto owner = state_->world.resolve(descriptor.owner);
    if (!owner) return std::unexpected(owner.error());
    auto pose = body_pose(descriptor.world_transform, collider.local_offset, descriptor.entity);
    if (!pose) return std::unexpected(pose.error());
    const auto matrix = state_->world.world_transform(*entity);
    if (!matrix) return std::unexpected(matrix.error());
    // An authored descriptor can predate a play-world mutation.
    if (matrix->rows != descriptor.world_transform.rows) {
        pose = body_pose(*matrix, collider.local_offset, descriptor.entity);
        if (!pose) return std::unexpected(pose.error());
    }
    const auto shape = create_shape(collider.shape);
    if (!shape) return fail(shape.error().code, shape.error().message, path);
    auto& interface = state_->system.GetBodyInterface();
    auto motion = JPH::EMotionType::Static;
    if (collider.layer == Layer::world_dynamic) motion = JPH::EMotionType::Dynamic;
    if (collider.layer == Layer::character) motion = JPH::EMotionType::Kinematic;
    JPH::BodyCreationSettings settings{*shape, pose->center, pose->rotation, motion,
        static_cast<JPH::ObjectLayer>(collider.layer)};
    settings.mIsSensor = collider.is_trigger || broad_layer(settings.mObjectLayer) == sensor;
    if (motion != JPH::EMotionType::Static) {
        const auto mass = settings.GetMassProperties();
        const std::array components{mass.mMass, mass.mInertia(0, 0), mass.mInertia(1, 1), mass.mInertia(2, 2)};
        if (std::ranges::any_of(components, [](float value) {
            return value <= 0 || !std::isfinite(value) || !std::isfinite(1.f / value);
        })) {
            return fail("E_PHYSICS_SHAPE", "Moving collider mass or inertia is outside the supported range", path);
        }
    }
    if (auto synced = state_->synchronize(); !synced) return std::unexpected(synced.error());
    auto* body = interface.CreateBody(settings);
    if (!body) return fail("E_PHYSICS_CAPACITY", "Physics session body capacity exceeded", path);

    const auto id = body->GetID();
    BodyHandle handle{};
    try {
        handle.value = state_->handles.create();
    } catch (...) {
        interface.DestroyBody(id);
        throw;
    }
    state_->handle_ids[handle.value.index] = id;
    state_->bodies[id.GetIndex()] = State::Body{
        handle, id, descriptor.entity, *entity, descriptor.owner, *owner, collider.layer, collider.local_offset, *matrix, {}};
    interface.AddBody(id, JPH::EActivation::DontActivate);
    if (collider.layer == Layer::world_static) ++state_->static_geometry_revision;
    return handle;
}

Result<void> QueryWorld::remove(BodyHandle body)
{
    return state_->remove_body(body);
}

Result<void> QueryWorld::validate(BodyHandle body) const
{
    if (auto valid = state_->handles.validate(body.value); !valid) return valid;
    const auto& record = *state_->by_id(state_->handle_ids[body.value.index]);
    if (state_->world.resolve(record.entity_id) != record.entity || state_->world.resolve(record.owner_id) != record.owner) {
        return fail("E_STALE_HANDLE", "Collider entity or owner is no longer live", record.entity_id.str());
    }
    return {};
}

Result<BodyHandle> QueryWorld::attach_character(kernel::Handle entity, const motor::AuthoredMotor& setup)
{
    const auto body = std::ranges::find_if(state_->bodies, [entity](const auto& entry) {
        return entry && entry->entity == entity;
    });
    if (body == state_->bodies.end()) return fail("E_CHARACTER_CONFIG", "Missing Character query proxy", setup.entity.str());
    auto& registration = **body;
    auto& interface = state_->system.GetBodyInterface();
    const auto& configured = setup.settings;
    if (registration.motor || interface.GetObjectLayer(registration.id) != static_cast<JPH::ObjectLayer>(Layer::character)
        || !representable(configured.step_height) || !representable(configured.ground_snap_distance)) {
        return fail("E_CHARACTER_CONFIG", "Invalid CharacterVirtual registration", setup.entity.str());
    }

    const auto center_height = setup.height_m / 2;
    JPH::CharacterVirtualSettings settings;
    settings.mShape = interface.GetShape(registration.id);
    settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), static_cast<float>(center_height - setup.radius_m));
    settings.mMaxSlopeAngle = static_cast<float>(configured.max_slope_radians);
    JPH::Ref<JPH::CharacterVirtual> character = new JPH::CharacterVirtual(&settings, interface.GetPosition(registration.id),
        JPH::Quat::sIdentity(), &state_->system);
    character->SetCharacterVsCharacterCollision(&state_->virtual_collisions);
    state_->virtual_collisions.Add(character);

    JPH::CharacterVirtual::ExtendedUpdateSettings update;
    // The stair's horizontal sweep already lifts the probe shape by the character padding.
    const auto step_up = std::max(0.0f, static_cast<float>(configured.step_height) - character->GetCharacterPadding());
    update.mWalkStairsStepUp = JPH::Vec3(0, step_up, 0);
    update.mStickToFloorStepDown = JPH::Vec3(0, -static_cast<float>(configured.ground_snap_distance), 0);
    registration.motor = State::VirtualCharacter{std::move(character), update, center_height,
        static_cast<float>(setup.radius_m), static_cast<float>(configured.step_height)};
    return registration.handle;
}

Result<void> QueryWorld::drive_characters(std::span<const CharacterDrive> drives, std::uint64_t tick,
    const CharacterCommit& commit)
{
    if (auto synced = synchronize(); !synced) return synced;
    for (const auto& drive : drives) {
        if (auto valid = validate(drive.body); !valid) return valid;
        const auto& body = *state_->by_id(state_->handle_ids[drive.body.value.index]);
        if (!body.motor || !representable(drive.velocity_mps) || drive.velocity_mps.z != 0) {
            return fail("E_CHARACTER_INTENT", "Character movement requires a finite horizontal velocity",
                body.entity_id.str());
        }
    }

    JPH::StateRecorderImpl saved;
    for (const auto& drive : drives) {
        state_->by_id(state_->handle_ids[drive.body.value.index])->motor->character->SaveState(saved);
    }
    const auto restore = [&] {
        saved.Rewind();
        for (const auto& drive : drives) {
            state_->by_id(state_->handle_ids[drive.body.value.index])->motor->character->RestoreState(saved);
        }
    };

    constexpr auto rate = static_cast<float>(kernel::FixedClock::ticks_per_second);
    constexpr auto delta = 1.0f / rate;
    const auto gravity = state_->system.GetGravity();
    JPH::TempAllocatorMalloc allocator;
    std::vector<motor::CharacterState> completed;
    completed.reserve(drives.size());
    for (const auto& drive : drives) {
        const auto& body = *state_->by_id(state_->handle_ids[drive.body.value.index]);
        auto& character = *body.motor->character;
        const auto start = character.GetPosition();
        character.UpdateGroundVelocity();
        const auto vertical = character.GetLinearVelocity().GetY();
        const auto ground_velocity = character.GetGroundVelocity();
        const bool resting = character.GetGroundState() == JPH::CharacterVirtual::EGroundState::OnGround
            && vertical - ground_velocity.GetY() < 0.1f;
        auto velocity = resting ? ground_velocity : JPH::Vec3(0, vertical, 0);
        const auto desired = character.CancelVelocityTowardsSteepSlopes(jolt_vector(drive.velocity_mps));
        velocity += (resting ? state_->limit_step(body, desired, delta) : desired) + gravity * delta;
        character.SetLinearVelocity(velocity);
        character.ExtendedUpdate(delta, gravity, body.motor->update, {}, LayerFilter(camera_layers),
            State::Filter(*state_, body.owner), {}, allocator);

        auto foot = world_vector(character.GetPosition());
        foot.z -= body.motor->center_height;
        const auto actual = world_vector((character.GetPosition() - start) * rate);
        if (!representable(foot) || !representable(actual) || character.GetMaxHitsExceeded()) {
            restore();
            return fail("E_CHARACTER_PHYSICS", "Character movement exceeded the supported pose or contact range",
                body.entity_id.str());
        }
        completed.push_back({body.entity, foot, actual, ground_state(character.GetGroundState()), tick});
    }
    if (auto published = commit(completed); !published) {
        restore();
        return published;
    }
    return {};
}

Result<void> QueryWorld::synchronize() { return state_->synchronize(); }

Result<std::optional<QueryHit>> QueryWorld::raycast(Vec3 origin, Vec3 direction, double distance, QueryFilter filter) const
{
    if (auto valid = state_->validate_filter(filter); !valid) return std::unexpected(valid.error());
    if (!representable(origin) || !representable(direction) || !representable(distance) || distance < 0
        || std::abs(length(direction) - 1) > unit_tolerance) {
        return fail("E_PHYSICS_QUERY", "Raycast requires a finite origin, unit direction and nonnegative distance");
    }
    if (distance == 0) return std::nullopt;
    if (auto synced = state_->synchronize(); !synced) return std::unexpected(synced.error());
    const JPH::RRayCast ray{jolt_vector(origin), jolt_vector(direction) * static_cast<float>(distance)};
    JPH::AllHitCollisionCollector<JPH::CastRayCollector> hits;
    state_->system.GetNarrowPhaseQuery().CastRay(ray, {}, hits, {}, LayerFilter(filter.layers),
        State::Filter(*state_, filter.excluded_owner));
    if (!hits.HadHit()) return std::nullopt;
    const auto hit = state_->closest(hits.mHits, [](const auto& result) { return result.mBodyID; });
    const auto point = ray.GetPointOnRay(hit->mFraction);
    const JPH::BodyLockRead lock(state_->system.GetBodyLockInterface(), hit->mBodyID);
    if (!lock.Succeeded()) return fail("E_STALE_HANDLE", "Ray hit body is no longer live");
    const auto normal = lock.GetBody().GetWorldSpaceSurfaceNormal(hit->mSubShapeID2, point);
    return QueryHit{state_->by_id(hit->mBodyID)->owner, world_vector(point), world_vector(normal),
        distance * hit->mFraction};
}

Result<std::optional<QueryHit>> QueryWorld::sweep_sphere(
    Vec3 center, double radius, Vec3 displacement, QueryFilter filter) const
{
    if (auto valid = state_->validate_filter(filter); !valid) return std::unexpected(valid.error());
    if (!representable(center) || !representable(displacement) || radius < 0
        || (radius != 0 && !positive_extent(radius))) {
        return fail("E_PHYSICS_QUERY", "Sweep requires a finite center and displacement and a nonnegative radius");
    }
    const auto distance = length(displacement);
    if (distance == 0) return std::nullopt;
    if (radius == 0) return raycast(center, {displacement.x / distance, displacement.y / distance,
        displacement.z / distance}, distance, filter);
    if (auto synced = state_->synchronize(); !synced) return std::unexpected(synced.error());

    const auto start = jolt_vector(center);
    const JPH::SphereShape sphere(static_cast<float>(radius));
    const auto sweep = JPH::RShapeCast::sFromWorldTransform(&sphere, JPH::Vec3::sOne(),
        JPH::RMat44::sTranslation(start), jolt_vector(displacement));
    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = true;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AllHitCollisionCollector<JPH::CastShapeCollector> hits;
    state_->system.GetNarrowPhaseQuery().CastShape(sweep, settings, start, hits, {}, LayerFilter(filter.layers),
        State::Filter(*state_, filter.excluded_owner));
    if (!hits.HadHit()) return std::nullopt;
    const auto hit = state_->closest(hits.mHits, [](const auto& result) { return result.mBodyID2; });
    const auto normal = (-hit->mPenetrationAxis).NormalizedOr(JPH::Vec3::sZero());
    return QueryHit{state_->by_id(hit->mBodyID2)->owner, world_vector(hit->mContactPointOn2 + start),
        world_vector(normal), distance * hit->mFraction};
}

Result<OverlapResult> QueryWorld::overlap_sphere(
    Vec3 center, double radius, QueryFilter filter, std::size_t max_results) const
{
    if (auto valid = state_->validate_filter(filter); !valid) return std::unexpected(valid.error());
    if (!representable(center) || radius < 0 || (radius != 0 && !positive_extent(radius))
        || max_results == 0 || max_results > max_overlap_results) {
        return fail("E_PHYSICS_QUERY", "Overlap requires a finite center, nonnegative radius and a result limit in [1, 1024]");
    }
    if (auto synced = state_->synchronize(); !synced) return std::unexpected(synced.error());

    auto& query = state_->system.GetNarrowPhaseQuery();
    const auto position = jolt_vector(center);
    const auto layers = LayerFilter(filter.layers);
    const auto filter_bodies = State::Filter(*state_, filter.excluded_owner);
    std::map<std::array<std::uint8_t, 16>, kernel::Handle> owners;
    const auto collect = [&](JPH::BodyID id) {
        const auto& body = *state_->by_id(id);
        owners.try_emplace(body.owner_id.bytes, body.owner);
    };
    if (radius == 0) {
        JPH::AllHitCollisionCollector<JPH::CollidePointCollector> hits;
        query.CollidePoint(position, hits, {}, layers, filter_bodies);
        for (const auto& hit : hits.mHits) collect(hit.mBodyID);
    } else {
        const JPH::SphereShape sphere(static_cast<float>(radius));
        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
        query.CollideShape(&sphere, JPH::Vec3::sOne(), JPH::RMat44::sTranslation(position), {}, position,
            hits, {}, layers, filter_bodies);
        for (const auto& hit : hits.mHits) collect(hit.mBodyID2);
    }

    OverlapResult result{.truncated = owners.size() > max_results};
    result.entities.reserve(std::min(max_results, owners.size()));
    for (const auto& [uuid, owner] : owners) {
        if (result.entities.size() == max_results) break;
        result.entities.push_back(owner);
    }
    return result;
}

Result<bool> QueryWorld::capsule_clear(
    Vec3 start, Vec3 end, double radius, double height, QueryFilter filter) const
{
    if (auto valid = state_->validate_filter(filter); !valid) return std::unexpected(valid.error());
    const auto half_cylinder = height / 2 - radius;
    const Vec3 displacement{end.x - start.x, end.y - start.y, end.z - start.z};
    const Vec3 center{start.x, start.y, start.z + height / 2};
    if (!representable(center) || !representable(end) || !representable(displacement)
        || !positive_extent(radius) || !representable(height) || half_cylinder < 0) {
        return fail("E_PHYSICS_QUERY", "Capsule clearance requires finite segment endpoints and capsule dimensions");
    }
    if (auto synced = state_->synchronize(); !synced) return std::unexpected(synced.error());
    const auto start_center = jolt_vector(center);
    const auto pose = JPH::RMat44::sTranslation(start_center);
    const auto layers = LayerFilter(filter.layers);
    const auto bodies = State::Filter(*state_, filter.excluded_owner, true);
    const auto& query = state_->system.GetNarrowPhaseQuery();
    const auto clear = [&](const JPH::Shape& shape) {
        JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> initial;
        query.CollideShape(&shape, JPH::Vec3::sOne(), pose, {}, start_center, initial, {}, layers, bodies);
        if (initial.HadHit()) return false;
        if (displacement.x == 0 && displacement.y == 0 && displacement.z == 0) return true;

        const auto sweep = JPH::RShapeCast::sFromWorldTransform(&shape, JPH::Vec3::sOne(), pose, jolt_vector(displacement));
        JPH::AnyHitCollisionCollector<JPH::CastShapeCollector> hit;
        JPH::ShapeCastSettings settings;
        settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
        query.CastShape(sweep, settings, start_center, hit, {}, layers, bodies);
        return !hit.HadHit();
    };
    const auto jolt_half_cylinder = static_cast<float>(half_cylinder);
    const auto jolt_radius = static_cast<float>(radius);
    if (jolt_half_cylinder == 0) return clear(JPH::SphereShape(jolt_radius));
    return clear(JPH::CapsuleShape(jolt_half_cylinder, jolt_radius));
}

Result<std::uint64_t> QueryWorld::static_geometry_revision() const
{
    if (auto synced = state_->synchronize(); !synced) return std::unexpected(synced.error());
    return state_->static_geometry_revision;
}

std::uint64_t QueryWorld::world_epoch() const { return state_->world.epoch(); }

struct Scene::Session {
    explicit Session(const world::AuthoringWorld& source) : world(source.create_play_world()), queries(*world) {}
    std::unique_ptr<world::PlayWorld> world;
    QueryWorld queries;
};

Scene::Scene() = default;
Scene::~Scene() = default;

Result<void> Scene::open_candidate(const std::filesystem::path& path)
{
    const auto authored = world::AuthoringWorld::load(path);
    if (!authored) return std::unexpected(authored.error());
    return open_candidate(*authored);
}

Result<void> Scene::open_candidate(const world::AuthoringWorld& authored)
{
    const auto bodies = authored.collider_bodies();
    if (!bodies) return std::unexpected(bodies.error());
    auto candidate = std::make_unique<Session>(authored);
    for (const auto& body : *bodies) {
        if (auto created = candidate->queries.add(body); !created) return std::unexpected(created.error());
    }
    active_.swap(candidate);
    return {};
}

world::PlayWorld* Scene::world() { return active_ ? active_->world.get() : nullptr; }
const world::PlayWorld* Scene::world() const { return active_ ? active_->world.get() : nullptr; }
QueryWorld* Scene::queries() { return active_ ? &active_->queries : nullptr; }
const QueryWorld* Scene::queries() const { return active_ ? &active_->queries : nullptr; }

}

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dphysics_djolt()
{
    return ModuleDefinition{
        .id = "maha.physics.jolt",
        .dependencies = {"maha.world"},
        .prepare = [](ModuleContext&) { physics::initialize_jolt(); },
        .register_services = [](ModuleContext& context) {
            context.service("physics.query", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Physics session has stopped");
            });
        },
    };
}

}
