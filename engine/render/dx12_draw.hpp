#pragma once

#include "engine/render/dx12_scene.hpp"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <utility>

namespace maha::render::dx12 {

using Microsoft::WRL::ComPtr;
using Resource = ComPtr<ID3D12Resource>;

[[noreturn]] inline void fail(std::string code, std::string message, std::string path = {})
{
    throw Dx12Failure{{std::move(code), std::move(message), std::move(path)}};
}

inline void check(ID3D12Device* device, HRESULT status, std::string_view operation, const char* code = "E_DX12")
{
    if (SUCCEEDED(status)) return;
    const auto removed = device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        fail("E_DX12_DEVICE_REMOVED", std::string(operation) + " failed at device removal " + std::to_string(removed));
    }
    fail(code, std::string(operation) + " failed with HRESULT " + std::to_string(status));
}

inline D3D12_RESOURCE_DESC buffer(UINT64 bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN,
            {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
}

inline D3D12_RESOURCE_DESC texture(unsigned w, unsigned h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                                   UINT16 mip_count = 1)
{
    return {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, w, h, 1, mip_count, format, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
}

inline Resource create_resource(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
                                D3D12_HEAP_TYPE type = D3D12_HEAP_TYPE_DEFAULT, const D3D12_CLEAR_VALUE* clear = nullptr)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    Resource resource;
    check(device, device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear,
        IID_PPV_ARGS(&resource)), "allocate scene resource");
    return resource;
}

inline ComPtr<ID3D12DescriptorHeap> descriptor_heap(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                                   unsigned count, bool visible = false)
{
    D3D12_DESCRIPTOR_HEAP_DESC desc{type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
        : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device, device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "allocate scene descriptor heap");
    return heap;
}

inline D3D12_CPU_DESCRIPTOR_HANDLE cpu_descriptor(ID3D12Device* device, ID3D12DescriptorHeap* heap, unsigned index)
{
    auto handle = heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * device->GetDescriptorHandleIncrementSize(heap->GetDesc().Type);
    return handle;
}

inline D3D12_GPU_DESCRIPTOR_HANDLE gpu_descriptor(ID3D12Device* device, ID3D12DescriptorHeap* heap, unsigned index)
{
    auto handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<UINT64>(index) * device->GetDescriptorHandleIncrementSize(heap->GetDesc().Type);
    return handle;
}

inline ComPtr<ID3DBlob> compile(std::string_view source, const char* entry, const char* target, double& compile_ms)
{
    ComPtr<ID3DBlob> blob, errors;
    const auto start = std::chrono::steady_clock::now();
    const auto status = D3DCompile(source.data(), source.size(), "maha-scene.hlsl", nullptr, nullptr, entry, target,
        D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errors);
    compile_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (FAILED(status)) {
        const auto message = errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()),
            errors->GetBufferSize()) : std::string("compile failed");
        fail("E_DX12_SHADER", message, entry);
    }
    return blob;
}

inline ComPtr<ID3D12RootSignature> root_signature(ID3D12Device* device, std::span<const D3D12_ROOT_PARAMETER> params,
                                                 D3D12_ROOT_SIGNATURE_FLAGS flags,
                                                 std::span<const D3D12_STATIC_SAMPLER_DESC> samplers = {})
{
    D3D12_ROOT_SIGNATURE_DESC desc{static_cast<UINT>(params.size()), params.data(),
        static_cast<UINT>(samplers.size()), samplers.data(), flags};
    ComPtr<ID3DBlob> serialized, errors;
    check(device, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
        "serialize scene root signature", "E_DX12_SHADER_LAYOUT");
    ComPtr<ID3D12RootSignature> result;
    check(device, device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
        IID_PPV_ARGS(&result)), "create scene root signature", "E_DX12_PSO");
    return result;
}

inline D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc(ID3D12RootSignature* root, ID3DBlob* vertex, ID3DBlob* pixel)
{
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root;
    desc.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
    desc.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.SampleMask = UINT_MAX;
    desc.SampleDesc = {1, 0};
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    for (auto& target : desc.BlendState.RenderTarget) {
        target.SrcBlend = target.SrcBlendAlpha = D3D12_BLEND_ONE;
        target.DestBlend = target.DestBlendAlpha = D3D12_BLEND_ZERO;
        target.BlendOp = target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        target.LogicOp = D3D12_LOGIC_OP_NOOP;
        target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    desc.DepthStencilState.FrontFace = desc.DepthStencilState.BackFace =
        {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
    return desc;
}

struct TextureUpload {
    Resource resource, staging;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layout;
};

inline void upload_bytes(ID3D12Device* device, Resource& resource, std::span<const std::byte> bytes)
{
    if (!resource || resource->GetDesc().Width < bytes.size()) {
        resource = create_resource(device, buffer(bytes.size()), D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_HEAP_TYPE_UPLOAD);
    }
    void* mapped{};
    const D3D12_RANGE unread{0, 0};
    check(device, resource->Map(0, &unread, &mapped), "map scene upload");
    std::memcpy(mapped, bytes.data(), bytes.size());
    resource->Unmap(0, nullptr);
}

inline TextureUpload upload_texture(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
    std::span<const std::span<const std::byte>> planes, std::size_t pixel_size)
{
    const auto count = static_cast<UINT>(planes.size());
    TextureUpload result;
    result.layout.resize(count);
    UINT64 bytes{};
    device->GetCopyableFootprints(&desc, 0, count, 0, result.layout.data(), nullptr, nullptr, &bytes);
    if (!bytes || bytes == std::numeric_limits<UINT64>::max()) fail("E_RENDER_TEXTURE", "Invalid GPU texture layout");
    result.resource = create_resource(device, desc, D3D12_RESOURCE_STATE_COPY_DEST);
    result.staging = create_resource(device, buffer(bytes), D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_HEAP_TYPE_UPLOAD);
    void* mapped{};
    const D3D12_RANGE unread{0, 0};
    check(device, result.staging->Map(0, &unread, &mapped), "map texture staging");
    for (unsigned i = 0; i < count; ++i) {
        const auto& layout = result.layout[i];
        auto* dst = static_cast<std::byte*>(mapped) + layout.Offset;
        const auto row_bytes = static_cast<std::size_t>(layout.Footprint.Width) * pixel_size;
        for (unsigned y = 0; y < layout.Footprint.Height; ++y) {
            std::memcpy(dst + static_cast<std::size_t>(y) * layout.Footprint.RowPitch,
                planes[i].data() + y * row_bytes, row_bytes);
        }
    }
    result.staging->Unmap(0, nullptr);
    return result;
}

inline void create_srv(ID3D12Device* device, ID3D12Resource* resource, DXGI_FORMAT format,
                       D3D12_CPU_DESCRIPTOR_HANDLE handle, bool cube = false)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = format;
    desc.ViewDimension = cube ? D3D12_SRV_DIMENSION_TEXTURECUBE : D3D12_SRV_DIMENSION_TEXTURE2D;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    const auto levels = resource ? resource->GetDesc().MipLevels : 1;
    if (cube) desc.TextureCube.MipLevels = levels;
    else desc.Texture2D.MipLevels = levels;
    device->CreateShaderResourceView(resource, &desc, handle);
}

inline bool finite(std::span<const float> values)
{
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

inline std::array<float, 16> float_matrix(const kernel::Mat4& source, const char* code)
{
    std::array<float, 16> result{};
    std::size_t index{};
    for (const auto& row : source.rows) {
        for (const auto component : row) {
            if (!std::isfinite(component) || std::abs(component) > std::numeric_limits<float>::max()) {
                fail(code, "Matrix element exceeds finite GPU float range");
            }
            result[index++] = static_cast<float>(component);
        }
    }
    return result;
}

inline void transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    commands->ResourceBarrier(1, &barrier);
}

inline void record_upload(const TextureUpload& upload, ID3D12GraphicsCommandList* commands)
{
    for (unsigned i = 0; i < upload.layout.size(); ++i) {
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = upload.staging.Get();
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint = upload.layout[i];
        D3D12_TEXTURE_COPY_LOCATION dest{};
        dest.pResource = upload.resource.Get();
        dest.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dest.SubresourceIndex = i;
        commands->CopyTextureRegion(&dest, 0, 0, 0, &source, nullptr);
    }
    transition(commands, upload.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

}
