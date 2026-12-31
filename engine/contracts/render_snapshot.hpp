#pragma once

#include "engine/kernel/kernel.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace maha::contracts {

inline constexpr std::string_view cube_mesh = "builtin.cube";
inline constexpr std::string_view triangle_mesh = "builtin.triangle";

struct DrawInstance {
    std::string mesh;
    kernel::Mat4 world = kernel::Mat4::identity();
    std::array<float, 4> color{1, 1, 1, 1};
    std::optional<kernel::Uuid> entity;
};

struct RenderVertex {
    std::array<float, 3> position{};
    std::array<float, 3> normal{0, 0, 1};
    std::array<float, 4> tangent{1, 0, 0, 1};
    std::array<float, 2> uv0{};
    std::array<float, 2> uv1{};
    std::array<std::uint32_t, 4> joints{};
    std::array<float, 4> weights{};
    std::array<float, 4> color{1, 1, 1, 1};
};

struct RenderTextureMip {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> rgba;
};

struct RenderTexture {
    bool srgb{};
    std::vector<RenderTextureMip> mips;
};

struct RenderTextureBinding {
    std::uint32_t texture{};
    std::uint32_t uv_set{};
    std::uint32_t min_filter{};
    std::uint32_t mag_filter{};
    std::uint32_t wrap_s{10497};
    std::uint32_t wrap_t{10497};
};

struct RenderToonMaterial {
    std::vector<float> thresholds;
    std::array<float, 3> shadow_color_linear{0.2F, 0.2F, 0.2F};
    float outline_width_px{1.0F};
};

struct RenderMaterial {
    std::array<float, 4> base_color{1, 1, 1, 1};
    std::array<float, 3> emissive{};
    float metallic{1};
    float roughness{1};
    float normal_scale{1};
    float alpha_cutoff{0.5F};
    bool alpha_mask{};
    bool double_sided{};
    bool cast_shadows{true};
    bool receive_shadows{true};
    std::optional<RenderTextureBinding> base_color_texture;
    std::optional<RenderTextureBinding> normal_texture;
    std::optional<RenderTextureBinding> emissive_texture;
    std::optional<RenderTextureBinding> metallic_roughness_texture;
    std::optional<RenderTextureBinding> occlusion_texture;
    float occlusion_strength{1};
    std::optional<RenderToonMaterial> toon;
};

struct RenderPrimitive {
    std::vector<RenderVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::uint32_t material{};
    bool skinned{};
};

struct RenderHeadMask {
    bool whole_mesh{};
    std::optional<std::uint32_t> joint;
};

struct RenderAsset {
    std::string content_id;
    std::vector<RenderPrimitive> primitives;
    std::vector<RenderMaterial> materials;
    std::vector<RenderTexture> textures;
    // The same mesh can be instanced by nodes with different skins.
    std::vector<RenderHeadMask> node_head_masks;
};

struct RenderPose {
    std::uint64_t tick{};
    std::vector<kernel::Mat4> joint_palette;
};

struct ActorRenderPose {
    kernel::Uuid entity;
    std::size_t skin{};
    std::string skeleton_sha256;
    std::shared_ptr<const RenderPose> pose;
    std::optional<std::size_t> hand_joint;
};

struct RenderMeshDraw {
    std::shared_ptr<const RenderAsset> asset;
    std::uint32_t primitive{};
    kernel::Mat4 world = kernel::Mat4::identity();
    std::shared_ptr<const RenderPose> pose;
    std::array<float, 4> tint{1, 1, 1, 1};
    std::optional<kernel::Uuid> entity;
    bool visible{true};
    bool casts_shadow{true};
    bool world_outline{true};
    bool viewmodel{};
    std::optional<std::size_t> cooked_node;
};

struct RenderCubeMip {
    std::uint32_t size{};
    std::array<std::vector<std::array<float, 4>>, 6> faces;
};

struct RenderIbl {
    std::vector<RenderCubeMip> irradiance, prefiltered;
    std::uint32_t brdf_width{}, brdf_height{};
    std::vector<std::array<float, 2>> brdf_rg;
};

struct RenderSceneLighting {
    kernel::Vec3 eye_m;
    kernel::Vec3 light_direction{-0.4, -0.3, 1};
    float light_lux{1};
    float exposure_ev{};
    std::shared_ptr<const RenderIbl> ibl;
    std::array<float, 3> outline_color{0.02F, 0.02F, 0.03F};
    float toon_ambient{0.40F};
    float toon_shadow_strength{0.85F};
    float toon_softness{0.045F};
    float toon_face_fill{0.75F};
};

struct RenderDebugOverlay {
    std::uint64_t tick{};
    unsigned player_hp{};
    unsigned enemy_hp{};
    unsigned cooldown_ticks{};
    std::string phase;
};

enum class RenderVfxBlend { additive, alpha, premultiplied };
enum class RenderVfxShape { solid, soft_disc, beam };

struct RenderVfxVertex {
    std::array<float, 3> position{};
    std::array<float, 2> uv{};
    // Linear HDR; only premultiplied batches include the vertex opacity in RGB.
    std::array<float, 4> color{1, 1, 1, 1};
    float age{}, seed{}; // Normalized lifetime and a stable per-particle noise offset.
    std::array<float, 3> normal{};
};

struct RenderVfxBatch {
    std::vector<RenderVfxVertex> vertices; // World-space triangle list.
    std::shared_ptr<const RenderTextureMip> texture; // Immutable linear RGBA8.
    RenderVfxBlend blend{RenderVfxBlend::additive};
    RenderVfxShape shape{RenderVfxShape::solid};
    float soft_distance{}; // Fade distance at opaque surfaces, in metres.
    float beam_core{0.12F}; // Core radius relative to ribbon half-width.
    std::shared_ptr<const RenderTextureMip> noise;
    float dissolve{}, erosion{}, fresnel_power{};
    std::array<float, 3> rim{};
    bool lit{};
};

inline constexpr std::size_t max_vfx_lights = 8;

struct RenderVfxLight {
    std::array<float, 3> position{};
    float radius{};
    std::array<float, 3> radiance{};
    std::array<float, 3> direction{};
    float cone_cos{-1};
};

struct RenderSnapshot {
    std::vector<DrawInstance> draws;
    kernel::Mat4 view_projection = kernel::Mat4::identity();
    std::uint64_t tick{};
    std::uint64_t world_epoch{};
    std::uint64_t project_revision{};
    std::vector<RenderMeshDraw> mesh_draws;
    RenderSceneLighting lighting;
    std::optional<RenderDebugOverlay> overlay;
    std::vector<RenderVfxBatch> vfx;
    std::vector<RenderVfxLight> vfx_lights;
    // A reflected view changes front-face winding in the camera pass only.
    bool reflected_view{};
};

}
