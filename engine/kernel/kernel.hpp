#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace maha::kernel {

struct Diagnostic {
    std::string code;
    std::string message;
    std::string path;
};

template<class T> using Result = std::expected<T, Diagnostic>;

struct Uuid {
    std::array<std::uint8_t, 16> bytes{};
    static Result<Uuid> parse(std::string_view text);
    static Uuid generate();
    std::string str() const;
    friend bool operator==(const Uuid&, const Uuid&) = default;
};

struct Handle {
    std::uint64_t epoch{};
    std::uint32_t index{};
    std::uint32_t generation{};
    friend bool operator==(Handle, Handle) = default;
};

class HandlePool {
public:
    HandlePool();
    HandlePool(const HandlePool&) = delete;
    HandlePool& operator=(const HandlePool&) = delete;
    Handle create();
    Result<void> validate(Handle handle) const;
    Result<void> destroy(Handle handle);
    void reset();
    std::uint64_t epoch() const noexcept { return epoch_; }
private:
    struct Slot {
        std::uint32_t generation{1};
        bool alive{true};
    };
    std::uint64_t epoch_{};
    std::vector<Slot> slots_;
    std::vector<std::uint32_t> free_;
};

struct OwnerToken {
    std::uint64_t value{};
    explicit operator bool() const { return value != 0; }
    friend bool operator==(OwnerToken, OwnerToken) = default;
};

using CancelSource = std::stop_source;
using CancelToken = std::stop_token;

class CancelScope {
public:
    CancelScope() = default;
    CancelScope(const CancelScope&) = delete;
    CancelScope& operator=(const CancelScope&) = delete;
    ~CancelScope() { cancel(); }
    CancelToken token() const { return source_.get_token(); }
    void cancel() { source_.request_stop(); }
private:
    CancelSource source_;
};

struct Vec3 { double x{}, y{}, z{}; };
struct Vec4 { double x{}, y{}, z{}, w{}; };
struct Quat { double x{}, y{}, z{}, w{1}; };
using MatrixRow = std::array<double, 4>;

struct Mat4 {
    std::array<MatrixRow, 4> rows{};
    static Mat4 identity();
};

struct Transform {
    Vec3 translation{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
};

struct TransformNode {
    Transform local;
    std::optional<std::size_t> parent;
};

Mat4 operator*(const Mat4& left, const Mat4& right);
Vec4 operator*(Vec4 value, const Mat4& matrix);
Result<Mat4> inverse(Mat4 matrix);
Result<Mat4> local_matrix(const Transform& transform);
Result<std::vector<Mat4>> world_matrices(std::span<const TransformNode> nodes);
Result<Mat4> look_to_lh(Vec3 eye, Vec3 direction, Vec3 up);
Result<Mat4> perspective_lh(double vertical_fov, double aspect, double near_plane, double far_plane);
Vec3 gltf_to_world(Vec3 value);
Vec3 world_to_gltf(Vec3 value);
double radians_from_degrees(double degrees);
double meters_from_centimeters(double centimeters);

}
