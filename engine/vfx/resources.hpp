#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include <aetherfx/aetherfx.h>

namespace maha::vfx {

using Compiled = std::unique_ptr<aetherfx_compiled, decltype(&aetherfx_compiled_free)>;
using Runtime = std::unique_ptr<aetherfx_runtime, decltype(&aetherfx_runtime_free)>;

struct Texture {
    std::shared_ptr<const contracts::RenderTextureMip> image;
    int frames{};
};

struct Resources {
    Compiled plan{nullptr, aetherfx_compiled_free};
    double duration{}, speed{};
    std::vector<Texture> textures;
    std::vector<aetherfx_material> materials;
    std::size_t pixels{};

    Resources(const std::string& hash, const std::string& bytes);
};

struct Transform {
    kernel::Vec3 origin;
    double yaw{};
    float scale{1};
};

struct Frame {
    contracts::RenderSnapshot& snapshot;
    std::size_t vertices{};
    bool truncated{};
};

void draw(Frame& frame, const Resources& resources, const aetherfx_runtime* runtime, Transform transform);
void check_status(int result, std::string_view id);

}
