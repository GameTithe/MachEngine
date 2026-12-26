#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include <d3d12.h>

namespace maha::render {

inline D3D12_TEXTURE_ADDRESS_MODE sampler_wrap(std::uint32_t wrap)
{
    if (wrap == 33071) return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    if (wrap == 33648) return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
}

inline D3D12_SAMPLER_DESC material_sampler(const contracts::RenderTextureBinding& binding)
{
    const auto min = binding.min_filter;
    const auto point_or_linear = [](bool point) { return point ? D3D12_FILTER_TYPE_POINT : D3D12_FILTER_TYPE_LINEAR; };
    D3D12_SAMPLER_DESC desc{};
    desc.Filter = D3D12_ENCODE_BASIC_FILTER(point_or_linear(min == 9728 || min == 9984 || min == 9986),
        point_or_linear(binding.mag_filter == 9728), point_or_linear(min == 9984 || min == 9985),
        D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    desc.AddressU = sampler_wrap(binding.wrap_s);
    desc.AddressV = sampler_wrap(binding.wrap_t);
    desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    desc.MaxAnisotropy = 1;
    desc.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    desc.MaxLOD = min == 9728 || min == 9729 ? 0.0F : D3D12_FLOAT32_MAX;
    return desc;
}

}
