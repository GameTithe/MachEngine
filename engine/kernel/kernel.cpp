#include "engine/kernel/kernel.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <ranges>
#include <stdexcept>

namespace maha::kernel {
namespace {

std::atomic_uint64_t next_epoch{1};

std::unexpected<Diagnostic> invalid(std::string code, std::string message, std::string path = {})
{
    return std::unexpected(Diagnostic{std::move(code), std::move(message), std::move(path)});
}

int hex_value(char value)
{
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

bool finite(Vec3 value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool finite(const Mat4& matrix)
{
    return std::ranges::all_of(matrix.rows, [](const auto& row) {
        return std::ranges::all_of(row, [](double value) { return std::isfinite(value); });
    });
}

double dot(Vec3 a, Vec3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x}; }

Result<Vec3> unit(Vec3 input)
{
    const double length = std::hypot(input.x, input.y, input.z);
    if (!std::isfinite(length) || length == 0) return invalid("E_MATH", "Expected a finite nonzero axis");
    return Vec3{input.x / length, input.y / length, input.z / length};
}

}

Result<Uuid> Uuid::parse(std::string_view text)
{
    if (text.size() != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-') {
        return invalid("E_UUID", "Expected an 8-4-4-4-12 UUID");
    }
    Uuid value;
    for (std::size_t position = 0, byte = 0; position < text.size(); ++byte) {
        if (position == 8 || position == 13 || position == 18 || position == 23) ++position;
        const int a = hex_value(text[position++]);
        const int b = hex_value(text[position++]);
        if (a < 0 || b < 0) return invalid("E_UUID", "UUID contains a non-hexadecimal digit");
        value.bytes[byte] = static_cast<std::uint8_t>(16*a + b);
    }
    return value;
}

Uuid Uuid::generate()
{
    std::random_device source;
    std::uniform_int_distribution<unsigned> byte(0, 255);
    Uuid uuid;
    for (auto& value : uuid.bytes) value = static_cast<std::uint8_t>(byte(source));
    uuid.bytes[6] = static_cast<std::uint8_t>((uuid.bytes[6] & 0x0f) | 0x40);
    uuid.bytes[8] = static_cast<std::uint8_t>((uuid.bytes[8] & 0x3f) | 0x80);
    return uuid;
}

std::string Uuid::str() const
{
    constexpr std::string_view digits = "0123456789abcdef";
    std::string text;
    text.reserve(36);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) text += '-';
        text += digits[bytes[i] >> 4];
        text += digits[bytes[i] & 0xf];
    }
    return text;
}

HandlePool::HandlePool() { reset(); }

Handle HandlePool::create()
{
    if (!free_.empty()) {
        const auto index = free_.back();
        free_.pop_back();
        slots_[index].alive = true;
        return {epoch_, index, slots_[index].generation};
    }
    if (slots_.size() >= std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("Handle pool slot limit reached");
    }
    const auto index = static_cast<std::uint32_t>(slots_.size());
    slots_.emplace_back();
    return {epoch_, index, slots_.back().generation};
}

Result<void> HandlePool::validate(Handle handle) const
{
    if (handle.epoch != epoch_) return invalid("E_STALE_HANDLE", "World epoch differs");
    if (handle.index >= slots_.size()) return invalid("E_STALE_HANDLE", "Slot is out of range");
    const auto& slot = slots_[handle.index];
    if (!slot.alive || slot.generation != handle.generation) {
        return invalid("E_STALE_HANDLE", "Slot generation is invalid");
    }
    return {};
}

Result<void> HandlePool::destroy(Handle handle)
{
    if (auto result = validate(handle); !result) return result;
    auto& slot = slots_[handle.index];
    if (slot.generation < std::numeric_limits<std::uint32_t>::max()) {
        free_.push_back(handle.index);
        ++slot.generation;
    }
    slot.alive = false;
    return {};
}

void HandlePool::reset()
{
    epoch_ = next_epoch.fetch_add(1, std::memory_order_relaxed);
    if (epoch_ == 0) std::terminate();
    slots_.clear();
    free_.clear();
}

Mat4 Mat4::identity()
{
    Mat4 result;
    for (std::size_t i = 0; i < 4; ++i) result.rows[i][i] = 1;
    return result;
}

Mat4 operator*(const Mat4& left, const Mat4& right)
{
    Mat4 result;
    for (std::size_t row = 0; row < 4; ++row)
        for (std::size_t col = 0; col < 4; ++col)
            for (std::size_t k = 0; k < 4; ++k)
                result.rows[row][col] += left.rows[row][k] * right.rows[k][col];
    return result;
}

Vec4 operator*(Vec4 vector, const Mat4& matrix)
{
    MatrixRow input{vector.x, vector.y, vector.z, vector.w};
    MatrixRow out{};
    for (std::size_t col = 0; col < 4; ++col)
        for (std::size_t row = 0; row < 4; ++row)
            out[col] += input[row] * matrix.rows[row][col];
    return {out[0], out[1], out[2], out[3]};
}

Result<Mat4> inverse(Mat4 matrix)
{
    if (!finite(matrix)) return invalid("E_MATH", "Matrix contains NaN or infinity");
    auto result = Mat4::identity();
    for (std::size_t col = 0; col < 4; ++col) {
        auto pivot = col;
        for (auto row = col + 1; row < 4; ++row) {
            if (std::abs(matrix.rows[row][col]) > std::abs(matrix.rows[pivot][col])) pivot = row;
        }
        const auto divisor = matrix.rows[pivot][col];
        if (divisor == 0) return invalid("E_MATH", "Matrix is singular");
        std::swap(matrix.rows[col], matrix.rows[pivot]);
        std::swap(result.rows[col], result.rows[pivot]);
        for (std::size_t k = 0; k < 4; ++k) {
            matrix.rows[col][k] /= divisor;
            result.rows[col][k] /= divisor;
        }
        for (std::size_t row = 0; row < 4; ++row) {
            if (row == col) continue;
            const double factor = matrix.rows[row][col];
            for (std::size_t k = 0; k < 4; ++k) {
                matrix.rows[row][k] -= factor * matrix.rows[col][k];
                result.rows[row][k] -= factor * result.rows[col][k];
            }
        }
    }
    if (!finite(result)) return invalid("E_MATH", "Matrix inverse is not finite");
    return result;
}

Result<Mat4> local_matrix(const Transform& transform)
{
    const auto [x, y, z, w] = transform.rotation;
    const auto length = std::hypot(std::hypot(x, y), std::hypot(z, w));
    if (!finite(transform.translation) || !finite(transform.scale) || !std::isfinite(length)
        || length == 0 || transform.scale.x <= 0 || transform.scale.y <= 0 || transform.scale.z <= 0) {
        return invalid("E_MATH", "Transform requires finite coordinates, positive scale and a nonzero quaternion");
    }
    const double a = x/length, b = y/length, c = z/length, d = w/length;
    auto result = Mat4::identity();
    result.rows[0] = {1 - 2*(b*b + c*c), 2*(a*b + c*d), 2*(a*c - b*d), 0};
    result.rows[1] = {2*(a*b - c*d), 1 - 2*(a*a + c*c), 2*(b*c + a*d), 0};
    result.rows[2] = {2*(a*c + b*d), 2*(b*c - a*d), 1 - 2*(a*a + b*b), 0};
    MatrixRow scale{transform.scale.x, transform.scale.y, transform.scale.z, 1};
    for (std::size_t row = 0; row < 3; ++row)
        for (auto& entry : result.rows[row]) entry *= scale[row];
    result.rows[3] = {transform.translation.x, transform.translation.y, transform.translation.z, 1};
    return result;
}

Result<std::vector<Mat4>> world_matrices(std::span<const TransformNode> nodes)
{
    enum class Visit { fresh, pending, done };
    std::vector<Visit> visited(nodes.size());
    std::vector<Mat4> matrices(nodes.size());
    std::vector<std::size_t> chain;
    for (std::size_t start = 0; start < nodes.size(); ++start) {
        std::optional<std::size_t> index = start;
        while (index) {
            if (*index >= nodes.size()) return invalid("E_PARENT", "Parent index is out of range", std::to_string(*index));
            if (visited[*index] == Visit::done) break;
            if (visited[*index] == Visit::pending) return invalid("E_PARENT_CYCLE", "Transform hierarchy contains a cycle", std::to_string(*index));
            visited[*index] = Visit::pending;
            chain.push_back(*index);
            index = nodes[*index].parent;
        }
        for (const auto current : chain | std::views::reverse) {
            auto matrix = local_matrix(nodes[current].local);
            if (!matrix) {
                matrix.error().path = std::to_string(current);
                return std::unexpected(matrix.error());
            }
            if (auto parent = nodes[current].parent) *matrix = *matrix * matrices[*parent];
            if (!finite(*matrix)) return invalid("E_MATH", "World matrix is not finite", std::to_string(current));
            matrices[current] = *matrix;
            visited[current] = Visit::done;
        }
        chain.clear();
    }
    return matrices;
}

Result<Mat4> look_to_lh(Vec3 eye, Vec3 direction, Vec3 up)
{
    if (!finite(eye)) return invalid("E_MATH", "Eye position is not finite");
    const auto forward = unit(direction);
    const auto normal_up = unit(up);
    if (!forward || !normal_up) return invalid("E_MATH", "View axes are degenerate");
    const auto right = unit(cross(*normal_up, *forward));
    if (!right) return std::unexpected(right.error());
    const auto vertical = cross(*forward, *right);
    Mat4 result;
    result.rows[0] = {right->x, vertical.x, forward->x, 0};
    result.rows[1] = {right->y, vertical.y, forward->y, 0};
    result.rows[2] = {right->z, vertical.z, forward->z, 0};
    result.rows[3] = {-dot(eye, *right), -dot(eye, vertical), -dot(eye, *forward), 1};
    if (!finite(result)) return invalid("E_MATH", "View matrix is not finite");
    return result;
}

Result<Mat4> perspective_lh(double vertical_fov, double aspect, double near_plane, double far_plane)
{
    if (!std::isfinite(vertical_fov) || !std::isfinite(aspect) || !std::isfinite(near_plane)
        || !std::isfinite(far_plane) || vertical_fov <= 0 || vertical_fov >= std::numbers::pi
        || aspect <= 0 || near_plane <= 0 || far_plane <= near_plane) {
        return invalid("E_MATH", "Invalid perspective parameters");
    }
    const double height = 1 / std::tan(vertical_fov / 2);
    const double depth = far_plane / (far_plane - near_plane);
    Mat4 result;
    result.rows[0][0] = height / aspect;
    result.rows[1][1] = height;
    result.rows[2] = {0, 0, depth, 1};
    result.rows[3][2] = -near_plane * depth;
    if (!finite(result)) return invalid("E_MATH", "Perspective matrix is not finite");
    return result;
}

Vec3 gltf_to_world(Vec3 value) { return {value.z, -value.x, value.y}; }
Vec3 world_to_gltf(Vec3 value) { return {-value.y, value.z, value.x}; }
double radians_from_degrees(double degrees) { return degrees * (std::numbers::pi / 180); }
double meters_from_centimeters(double centimeters) { return centimeters / 100; }

}
