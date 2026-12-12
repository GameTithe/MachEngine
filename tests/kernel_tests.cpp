#include "engine/kernel/kernel.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace maha::kernel;

void require(bool result, const char* message)
{
    if (!result) throw std::runtime_error(message);
}

bool close(double a, double b) { return std::abs(a - b) < 1e-10; }

int main()
try {
    const Uuid uuid = Uuid::generate();
    require(Uuid::parse(uuid.str()) == uuid && uuid.str()[14] == '4', "UUID v4 round trip");
    require(!Uuid::parse("01234567-0123-0123-0123-0123456789ag"), "Invalid UUID accepted");

    HandlePool pool;
    const auto handle = pool.create();
    require(pool.destroy(handle).has_value(), "Live handle release failed");
    const auto reused = pool.create();
    require(reused.index == handle.index && reused.generation != handle.generation, "Generation did not change");
    require(!pool.validate(handle) && pool.validate(handle).error().code == "E_STALE_HANDLE", "Stale generation accepted");
    HandlePool other;
    require(!other.validate(reused), "Foreign world accepted");
    pool.reset();
    require(!pool.validate(reused), "Old epoch accepted");

    CancelToken token;
    {
        CancelScope scope;
        token = scope.token();
        require(!token.stop_requested(), "Fresh scope was cancelled");
    }
    require(token.stop_requested(), "Scope cleanup did not cancel token");

    using std::numeric_limits;
    const auto axis = std::sqrt(0.5);
    const Transform parent{{0, 3, 0}, {0, 0, axis, axis}, {1, 1, 1}};
    std::array nodes{TransformNode{Transform{{2, 0, 1}}, 1}, TransformNode{parent, {}}};
    const auto world = world_matrices(nodes);
    require(world.has_value(), "Valid hierarchy rejected");
    const Vec4 position = Vec4{0, 0, 0, 1} * (*world)[0];
    require(close(position.x, 0) && close(position.y, 5) && close(position.z, 1), "Parent rotation/order mismatch");
    const auto inv = inverse((*world)[0]);
    require(inv.has_value(), "Rigid matrix inverse failed");
    const auto round_trip = position * *inv;
    require(close(round_trip.x, 0) && close(round_trip.y, 0) && close(round_trip.z, 0), "Matrix round trip mismatch");
    nodes[1].parent = 0;
    require(world_matrices(nodes).error().code == "E_PARENT_CYCLE", "Parent cycle accepted");
    nodes[1].parent.reset();
    nodes[0].local.translation.x = numeric_limits<double>::quiet_NaN();
    require(world_matrices(nodes).error().code == "E_MATH", "NaN accepted");
    nodes[0].local.translation.x = numeric_limits<double>::infinity();
    require(world_matrices(nodes).error().code == "E_MATH", "Infinity accepted");

    const auto view = look_to_lh({0, 0, 0}, {1, 0, 0}, {0, 0, 1}).value();
    require((Vec4{1, 0, 0, 1} * view).z == 1 && (Vec4{-1, 0, 0, 1} * view).z == -1, "View forward mismatch");
    const auto projection = perspective_lh(radians_from_degrees(60), 1, 0.1, 200).value();
    const auto near_value = Vec4{0, 0, 0.1, 1} * projection;
    const auto far_value = Vec4{0, 0, 200, 1} * projection;
    require(close(near_value.z / near_value.w, 0) && close(far_value.z / far_value.w, 1), "Depth does not map to [0, 1]");
    const auto [x, y, z] = world_to_gltf(gltf_to_world({2, -3, 4}));
    require(x == 2 && y == -3 && z == 4 && meters_from_centimeters(150) == 1.5, "Basis or unit round trip mismatch");
    return 0;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
