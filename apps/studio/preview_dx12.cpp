#include "preview_dx12.hpp"
#include "preview_shaders.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include "engine/render/dx12_sampler.hpp"
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <future>
#include <map>
#include <stdexcept>
#include <utility>

namespace maha::studio::preview {
namespace {
using Microsoft::WRL::ComPtr;
constexpr auto color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr auto depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr auto sample_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

void check(HRESULT result)
{
    if (FAILED(result)) throw std::runtime_error(std::format("미리보기 DX12 오류 {:#x}", static_cast<unsigned>(result)));
}

struct Pool {
    ComPtr<ID3D12DescriptorHeap> views;
    UINT stride{};
    std::vector<unsigned> free;
};

struct Texture {
    ComPtr<ID3D12Resource> resource;
    std::shared_ptr<Pool> pool;
    unsigned slot{};
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    explicit Texture(const std::shared_ptr<Pool>& owner) : pool(owner)
    {
        if (pool->free.empty()) throw std::runtime_error("미리보기 텍스처 슬롯 부족");
        slot = pool->free.back();
        pool->free.pop_back();
        gpu = pool->views->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += slot * pool->stride;
    }
    Texture(const Texture&) = delete;
    ~Texture() { pool->free.push_back(slot); }
    void bind(ID3D12Device* device) const
    {
        auto cpu = pool->views->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += slot * pool->stride;
        device->CreateShaderResourceView(resource.Get(), nullptr, cpu);
    }
};

struct Target : Texture {
    using Texture::Texture;
    unsigned width{}, height{};
    ComPtr<ID3D12Resource> depth;
    ComPtr<ID3D12DescriptorHeap> rtv, dsv;
};
struct Scene {
    struct Draw : Batch { std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 5> samplers; };
    ComPtr<ID3D12Resource> vertices, indices;
    D3D12_VERTEX_BUFFER_VIEW vb{};
    D3D12_INDEX_BUFFER_VIEW ib{};
    std::vector<std::shared_ptr<Texture>> textures;
    ComPtr<ID3D12DescriptorHeap> samplers;
    std::vector<Draw> draws;

    void materials(ID3D12Device* device, const std::vector<Batch>& batches)
    {
        // glTF has seven minification choices including the unspecified filter,
        // three magnification choices and three addressing modes on each axis.
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
        heap.NumDescriptors = 7 * 3 * 3 * 3;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&samplers)));
        const auto stride = device->GetDescriptorHandleIncrementSize(heap.Type);
        std::map<std::array<unsigned, 4>, D3D12_GPU_DESCRIPTOR_HANDLE> handles;
        const auto sampler = [&](const std::optional<contracts::RenderTextureBinding>& binding) {
            const auto b = binding.value_or(contracts::RenderTextureBinding{});
            const std::array key{b.min_filter, b.mag_filter, b.wrap_s, b.wrap_t};
            if (const auto found = handles.find(key); found != handles.end()) return found->second;
            if (handles.size() >= heap.NumDescriptors) throw std::runtime_error("재질 샘플러 한도 초과");
            auto cpu = samplers->GetCPUDescriptorHandleForHeapStart();
            auto gpu = samplers->GetGPUDescriptorHandleForHeapStart();
            cpu.ptr += handles.size() * stride;
            gpu.ptr += handles.size() * stride;
            const auto desc = render::material_sampler(b);
            device->CreateSampler(&desc, cpu);
            handles.emplace(key, gpu);
            return gpu;
        };
        for (const auto& batch : batches) {
            const auto& m = batch.material;
            draws.push_back({batch, {sampler(m.base_color_texture), sampler(m.normal_texture),
                sampler(m.metallic_roughness_texture), sampler(m.emissive_texture), sampler(m.occlusion_texture)}});
        }
    }
};
struct Frame {
    std::vector<std::shared_ptr<void>> keep;
    std::vector<ComPtr<ID3D12Resource>> uploads;
};

Float4 pack(const Float3& v, float w) { return {v[0], v[1], v[2], w}; }
struct Constants {
    Float4 center, eye, right, up, scale_pan, sun;
    Float4 base_color, emission_metal, surface, uv_sets, extra;
};
constexpr auto constant_count = sizeof(Constants) / sizeof(float);
static_assert(constant_count == 44);

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}

ComPtr<ID3DBlob> compile(const char* entry, const char* profile)
{
    ComPtr<ID3DBlob> code, error;
    const auto result = D3DCompile(shaders, sizeof(shaders) - 1, "MachPreview", nullptr, nullptr,
                                   entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &error);
    if (FAILED(result) && error) throw std::runtime_error(static_cast<const char*>(error->GetBufferPointer()));
    check(result);
    return code;
}

D3D12_RESOURCE_DESC image_desc(unsigned width, unsigned height, DXGI_FORMAT format,
                               D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = width;
    d.Height = height;
    d.DepthOrArraySize = d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Flags = flags;
    return d;
}

struct Pipeline {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> solid, wire;

    explicit Pipeline(ID3D12Device* device)
    {
        D3D12_ROOT_PARAMETER parameters[11]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants = {0, 0, constant_count};
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_DESCRIPTOR_RANGE ranges[10]{};
        for (unsigned i = 0; i < 10; ++i) {
            ranges[i] = {i < 5 ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV : D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                         1, i % 5, 0, 0};
            auto& parameter = parameters[1 + i];
            parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            parameter.DescriptorTable = {1, &ranges[i]};
            parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        const D3D12_ROOT_SIGNATURE_DESC signature{11, parameters, 0, nullptr,
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
        ComPtr<ID3DBlob> blob;
        check(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
        check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));

        constexpr auto per_vertex = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        const D3D12_INPUT_ELEMENT_DESC elements[]{
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), per_vertex, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal), per_vertex, 0},
            {"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, tangent), per_vertex, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color), per_vertex, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv0), per_vertex, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv1), per_vertex, 0}
        };
        const auto vs = compile("VS", "vs_5_0");
        const auto ps = compile("PS", "ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
        d.pRootSignature = root.Get();
        d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        d.InputLayout = {elements, 6};
        d.SampleMask = UINT_MAX;
        d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        d.RasterizerState.DepthClipEnable = TRUE;
        auto& blend = d.BlendState.RenderTarget[0];
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        d.DepthStencilState.DepthEnable = TRUE;
        d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.NumRenderTargets = 1;
        d.RTVFormats[0] = color_format;
        d.DSVFormat = depth_format;
        d.SampleDesc.Count = 1;
        check(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&solid)));
        d.RasterizerState.FillMode = D3D12_FILL_MODE_WIREFRAME;
        check(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&wire)));
    }
};
}

struct Renderer::Data {
    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIAdapter3> adapter;
    std::shared_ptr<Pool> pool = std::make_shared<Pool>();
    std::vector<Frame> frames;
    std::vector<std::shared_ptr<void>> sampled;
    ID3D12GraphicsCommandList* list{};
    Frame* frame{};
    std::future<std::unique_ptr<Pipeline>> preparing;
    std::unique_ptr<Pipeline> pipeline;
    std::shared_ptr<Scene> scene;
    std::shared_ptr<Target> target;

    ComPtr<ID3D12Resource> allocate(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
                                  D3D12_HEAP_TYPE type = D3D12_HEAP_TYPE_DEFAULT,
                                  const D3D12_CLEAR_VALUE* clear = nullptr)
    {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        ComPtr<ID3D12Resource> out;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&out)));
        return out;
    }

    ComPtr<ID3D12Resource> buffer(UINT64 size, bool upload)
    {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (!upload) return allocate(desc, D3D12_RESOURCE_STATE_COPY_DEST);
        return frame->uploads.emplace_back(allocate(desc, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_HEAP_TYPE_UPLOAD));
    }

    ComPtr<ID3D12Resource> geometry(const void* data, unsigned size, D3D12_RESOURCE_STATES state)
    {
        auto dst = buffer(size, false);
        auto src = buffer(size, true);
        void* mapped{};
        const D3D12_RANGE no_read{0, 0};
        check(src->Map(0, &no_read, &mapped));
        std::memcpy(mapped, data, size);
        src->Unmap(0, nullptr);
        list->CopyBufferRegion(dst.Get(), 0, src.Get(), 0, size);
        transition(list, dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state);
        return dst;
    }

    std::shared_ptr<Texture> upload(const contracts::RenderTexture& texture)
    {
        const auto& base = texture.mips.at(0);
        auto desc = image_desc(base.width, base.height, texture.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : color_format);
        desc.MipLevels = static_cast<UINT16>(texture.mips.size());
        auto dst = std::make_shared<Texture>(pool);
        dst->resource = allocate(desc, D3D12_RESOURCE_STATE_COPY_DEST);
        dst->bind(device.Get());
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(desc.MipLevels);
        UINT64 size{};
        device->GetCopyableFootprints(&desc, 0, desc.MipLevels, 0, layouts.data(), nullptr, nullptr, &size);
        for (unsigned i = 0; i < desc.MipLevels; ++i) {
            const auto& mip = texture.mips[i];
            const auto& rect = layouts[i].Footprint;
            if (mip.width != rect.Width || mip.height != rect.Height || mip.rgba.size() != 4ull * rect.Width * rect.Height)
                throw std::runtime_error("텍스처 밉맵 크기 오류");
        }
        auto src = buffer(size, true);
        BYTE* mapped{};
        const D3D12_RANGE no_read{0, 0};
        check(src->Map(0, &no_read, reinterpret_cast<void**>(&mapped)));
        for (unsigned i = 0; i < desc.MipLevels; ++i) {
            const auto& mip = texture.mips[i];
            const auto& layout = layouts[i];
            for (unsigned row = 0; row < mip.height; ++row)
                std::memcpy(mapped + layout.Offset + row * layout.Footprint.RowPitch,
                            mip.rgba.data() + row * mip.width * 4, mip.width * 4);
        }
        src->Unmap(0, nullptr);
        frame->keep.push_back(dst);
        for (unsigned i = 0; i < desc.MipLevels; ++i) {
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = dst->resource.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = i;
            from.pResource = src.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint = layouts[i];
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        }
        transition(list, dst->resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, sample_state);
        return dst;
    }

    void resize(unsigned width, unsigned height)
    {
        if (target && target->width == width && target->height == height) return;
        auto out = std::make_shared<Target>(pool);
        out->width = width;
        out->height = height;
        const auto color = image_desc(width, height, color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        const auto depth = image_desc(width, height, depth_format, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
        out->resource = allocate(color, sample_state);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = depth_format;
        clear.DepthStencil.Depth = 1;
        out->depth = allocate(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_HEAP_TYPE_DEFAULT, &clear);
        out->bind(device.Get());
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.NumDescriptors = 1;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        check(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&out->rtv)));
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        check(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&out->dsv)));
        device->CreateRenderTargetView(out->resource.Get(), nullptr, out->rtv->GetCPUDescriptorHandleForHeapStart());
        device->CreateDepthStencilView(out->depth.Get(), nullptr, out->dsv->GetCPUDescriptorHandleForHeapStart());
        target = std::move(out);
    }
};

Renderer::Renderer(ID3D12Device* device, ID3D12DescriptorHeap* views, unsigned first,
                   unsigned count, unsigned frames) : data_(std::make_unique<Data>())
{
    auto& d = *data_;
    d.device = device;
    d.frames.resize(frames);
    d.pool->stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d.pool->views = views;
    d.pool->free.reserve(count);
    for (unsigned i = 0; i < count; ++i) d.pool->free.push_back(first + i);
    ComPtr<IDXGIFactory4> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        factory->EnumAdapterByLuid(device->GetAdapterLuid(), IID_PPV_ARGS(&d.adapter));
}
Renderer::~Renderer() = default;

void Renderer::begin(ID3D12GraphicsCommandList* list, unsigned frame)
{
    auto& d = *data_;
    d.list = list;
    d.frame = &d.frames.at(frame);
    d.frame->uploads.clear();
    d.frame->keep.swap(d.sampled);
    d.sampled.clear();
}

ImTextureID Renderer::sample(const Surface& surface)
{
    if (surface.resource) data_->sampled.push_back(surface.resource);
    return surface.id;
}

Surface Renderer::upload(const contracts::RenderTexture& texture)
{
    const auto dst = data_->upload(texture);
    return {dst->gpu.ptr, dst};
}

bool Renderer::prepare()
{
    auto& d = *data_;
    if (d.pipeline) return true;
    if (!d.preparing.valid()) {
        d.preparing = std::async(std::launch::async, [device = d.device] {
            return std::make_unique<Pipeline>(device.Get());
        });
    }
    if (d.preparing.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    d.pipeline = d.preparing.get();
    return true;
}

void Renderer::load(const Model& model)
{
    auto& d = *data_;
    auto scene = std::make_shared<Scene>();
    // Even if an upload fails midway, resources referenced by copy commands
    // already queued on the editor's list must live through submission.
    d.frame->keep.push_back(scene);
    const auto vb_size = static_cast<unsigned>(model.vertices.size() * sizeof(Vertex));
    const auto ib_size = static_cast<unsigned>(model.indices.size() * sizeof(std::uint32_t));
    scene->vertices = d.geometry(model.vertices.data(), vb_size, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    scene->indices = d.geometry(model.indices.data(), ib_size, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    scene->vb = {scene->vertices->GetGPUVirtualAddress(), vb_size, sizeof(Vertex)};
    scene->ib = {scene->indices->GetGPUVirtualAddress(), ib_size, DXGI_FORMAT_R32_UINT};
    for (const auto& texture : model.textures) scene->textures.push_back(d.upload(texture));
    scene->textures.push_back(d.upload({false, {{1, 1, {255, 255, 255, 255}}}}));
    scene->materials(d.device.Get(), model.batches);
    d.scene = std::move(scene);
}

Surface Renderer::render(const Camera& camera, const Info& info, unsigned width, unsigned height)
{
    auto& d = *data_;
    d.resize(width, height);
    d.frame->keep.push_back(d.target);
    d.frame->keep.push_back(d.scene);
    const auto& rt = *d.target;
    auto* list = d.list;
    ID3D12DescriptorHeap* heaps[]{d.pool->views.Get(), d.scene->samplers.Get()};
    list->SetDescriptorHeaps(2, heaps);
    const auto rtv = rt.rtv->GetCPUDescriptorHandleForHeapStart();
    const auto dsv = rt.dsv->GetCPUDescriptorHandleForHeapStart();
    transition(list, rt.resource.Get(), sample_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    list->ClearRenderTargetView(rtv, camera.clear.data(), 0, nullptr);
    list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT rect{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &rect);
    list->SetGraphicsRootSignature(d.pipeline->root.Get());
    const bool wire = camera.mode == 1 || camera.mode == 4;
    list->SetPipelineState(wire ? d.pipeline->wire.Get() : d.pipeline->solid.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 1, &d.scene->vb);
    list->IASetIndexBuffer(&d.scene->ib);
    Constants c{};
    c.center = pack(info.center, 1.0f / info.radius);
    c.eye = pack(camera.eye, static_cast<float>(camera.mode));
    c.right = pack(camera.right, camera.toon ? 1.0f : 0.0f);
    c.up = pack(camera.up, camera.exposure);
    c.scale_pan = {camera.scale[0], camera.scale[1], camera.pan[0], camera.pan[1]};
    c.sun = {std::cos(camera.light) * 0.8f, std::sin(camera.light) * 0.8f, 0.6f, camera.clear[0]};
    const auto bind = [&](unsigned index, const std::optional<contracts::RenderTextureBinding>& map) {
        const auto& textures = d.scene->textures;
        const auto& view = map && map->texture < textures.size() - 1 ? textures[map->texture] : textures.back();
        list->SetGraphicsRootDescriptorTable(1 + index, view->gpu);
        return map ? static_cast<float>(map->uv_set + 1) : 0.0f;
    };
    for (const auto& batch : d.scene->draws) {
        const auto& m = batch.material;
        for (unsigned index = 0; index < batch.samplers.size(); ++index)
            list->SetGraphicsRootDescriptorTable(6 + index, batch.samplers[index]);
        c.base_color = m.base_color;
        c.emission_metal = pack(m.emissive, m.metallic);
        c.surface = {m.roughness, m.normal_scale, m.alpha_mask ? m.alpha_cutoff : -1.0f, m.occlusion_strength};
        c.uv_sets = {bind(0, m.base_color_texture), bind(1, m.normal_texture),
                     bind(2, m.metallic_roughness_texture), bind(3, m.emissive_texture)};
        c.extra[0] = bind(4, m.occlusion_texture);
        list->SetGraphicsRoot32BitConstants(0, constant_count, &c, 0);
        list->DrawIndexedInstanced(batch.count, 1, batch.first, 0, 0);
    }
    transition(list, rt.resource.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, sample_state);
    return {rt.gpu.ptr, d.target};
}

bool Renderer::low_memory(bool already_reduced) const
{
    DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
    const auto margin = (already_reduced ? 640ull : 384ull) << 20;
    return data_->adapter &&
        SUCCEEDED(data_->adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory)) &&
        memory.Budget > 0 && memory.CurrentUsage + margin > memory.Budget;
}

void Renderer::clear()
{
    data_->scene.reset();
    data_->target.reset();
}
}
