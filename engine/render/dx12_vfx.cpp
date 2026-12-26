#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "engine/render/dx12_vfx.hpp"
#include "engine/render/dx12_draw.hpp"
#include "engine/render/dx12_vfx_shader.hpp"

#include <map>

namespace maha::render {
namespace {

using namespace contracts;
using namespace dx12;
using Texture = std::shared_ptr<const RenderTextureMip>;

constexpr unsigned max_batches = 2048;
constexpr unsigned max_vertices = 1'200'000;
constexpr std::size_t max_texture_bytes = 512 * 1024 * 1024;
constexpr auto depth_read = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto rgba = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr auto hdr = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr unsigned glow_levels = 3;
constexpr unsigned texture_base = 2 + glow_levels;

struct Light {
    std::array<float, 3> position;
    float radius;
    std::array<float, 3> radiance;
    float pad{};
    std::array<float, 3> direction;
    float cone_cos;
};

struct Camera {
    std::array<float, 16> world_to_clip, clip_to_world;
    std::array<float, 3> eye;
    unsigned light_count{};
    std::array<float, 4> sun;
    std::array<Light, max_vfx_lights> lights{};
};

struct Material {
    unsigned blend, shape, textured, noise;
    float fade_distance, beam_core, dissolve, erosion;
    std::array<float, 3> rim;
    float fresnel_power;
    unsigned lit;
    std::array<unsigned, 3> pad{};
};

static_assert(sizeof(Camera) == (40 + 8 * 12) * 4 && sizeof(Material) == 16 * 4);
static_assert(sizeof(RenderVfxVertex) == 56);

struct Draw {
    unsigned first, count;
    unsigned sprite, noise;
    Material material;
};

struct Triangle {
    const RenderVfxVertex* first;
    unsigned batch;
    double depth;
};

struct Plan {
    std::vector<RenderVfxVertex> vertices;
    std::vector<Draw> draws;
    std::map<Texture, unsigned> descriptors;
    std::size_t texture_bytes{};
    Camera camera;
    bool glow{};

    unsigned slot(const Texture& image)
    {
        if (!image) return 0;
        // Reserve null, depth, and the highlight pyramid ahead of asset textures.
        const auto [entry, added] = descriptors.try_emplace(image, static_cast<unsigned>(descriptors.size()) + texture_base);
        if (added) {
            if (!image->width || !image->height || image->width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
                image->height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
                image->rgba.size() != static_cast<std::size_t>(image->width) * image->height * 4 ||
                image->rgba.size() > max_texture_bytes - texture_bytes) {
                fail("E_RENDER_VFX", "Invalid RGBA8 effect texture or texture budget exceeded");
            }
            texture_bytes += image->rgba.size();
        }
        return entry->second;
    }
};

double projected_depth(const RenderVfxVertex* triangle, const kernel::Mat4& projection)
{
    double z{}, w{};
    for (unsigned i = 0; i < 3; ++i) {
        const auto& p = triangle[i].position;
        for (unsigned axis = 0; axis < 3; ++axis) {
            z += p[axis] * projection.rows[axis][2];
            w += p[axis] * projection.rows[axis][3];
        }
    }
    z += 3 * projection.rows[3][2];
    w += 3 * projection.rows[3][3];
    return w > 1e-10 ? z / w : -1;
}

Plan plan_frame(const RenderSnapshot& snapshot)
{
    Plan plan;
    const auto& batches = snapshot.vfx;
    if (batches.size() > max_batches) fail("E_RENDER_VFX", "Too many effect batches in one frame");
    const auto& eye = snapshot.lighting.eye_m;
    plan.camera.eye = {static_cast<float>(eye.x), static_cast<float>(eye.y), static_cast<float>(eye.z)};
    const auto& direction = snapshot.lighting.light_direction;
    plan.camera.sun = {static_cast<float>(direction.x), static_cast<float>(direction.y),
        static_cast<float>(direction.z), snapshot.lighting.light_lux};
    if (!finite(plan.camera.sun) || snapshot.vfx_lights.size() > max_vfx_lights)
        fail("E_RENDER_VFX", "Invalid effect lighting or too many local lights");
    for (const auto& light : snapshot.vfx_lights) {
        if (!finite(light.position) || !finite(light.radiance) || !finite(light.direction) ||
            !std::isfinite(light.radius) || light.radius <= 0 ||
            !std::isfinite(light.cone_cos) || light.cone_cos < -1 || light.cone_cos > 1)
            fail("E_RENDER_VFX", "Invalid local effect light");
        plan.camera.lights[plan.camera.light_count++] = {
            light.position, light.radius, light.radiance, 0, light.direction, light.cone_cos};
    }
    plan.camera.world_to_clip = float_matrix(snapshot.view_projection, "E_RENDER_VFX");
    const auto inverse = kernel::inverse(snapshot.view_projection);
    if (!inverse || !finite(plan.camera.eye)) fail("E_RENDER_VFX", "Effect camera is not invertible or finite");
    plan.camera.clip_to_world = float_matrix(*inverse, "E_RENDER_VFX");

    std::vector<Draw> materials;
    materials.reserve(batches.size());
    bool order_dependent{};
    unsigned count{};
    for (const auto& batch : batches) {
        if (batch.vertices.size() % 3 || batch.vertices.size() > max_vertices - count)
            fail("E_RENDER_VFX", "Invalid effect triangle count or vertex budget exceeded");
        count += static_cast<unsigned>(batch.vertices.size());
        if ((batch.blend != RenderVfxBlend::additive && batch.blend != RenderVfxBlend::alpha &&
             batch.blend != RenderVfxBlend::premultiplied) ||
            (batch.shape != RenderVfxShape::solid && batch.shape != RenderVfxShape::soft_disc &&
             batch.shape != RenderVfxShape::beam) || !finite(batch.rim) ||
            !finite(std::array{batch.soft_distance, batch.beam_core, batch.dissolve, batch.erosion, batch.fresnel_power}) ||
            batch.soft_distance < 0 || batch.fresnel_power < 0 || batch.beam_core < 0 || batch.beam_core > 1)
            fail("E_RENDER_VFX", "Invalid effect material parameters");
        plan.glow |= batch.lit || batch.shape == RenderVfxShape::beam || batch.fresnel_power > 0;
        for (const auto& v : batch.vertices) {
            if (!finite(v.position) || !finite(v.uv) || !finite(v.color) || !finite(v.normal) ||
                !std::isfinite(v.age) || !std::isfinite(v.seed))
                fail("E_RENDER_VFX", "Effect vertex contains a non-finite value");
            plan.glow |= v.color[0] > 1 || v.color[1] > 1 || v.color[2] > 1;
        }
        const auto sprite = plan.slot(batch.texture);
        const auto noise = plan.slot(batch.noise);
        materials.push_back({0, 0, sprite, noise,
            {static_cast<unsigned>(batch.blend), static_cast<unsigned>(batch.shape), sprite, noise,
             batch.soft_distance, batch.beam_core, batch.dissolve, batch.erosion, batch.rim, batch.fresnel_power, batch.lit}});
        order_dependent |= batch.blend != RenderVfxBlend::additive;
    }

    plan.vertices.reserve(count);
    if (!order_dependent) {
        for (unsigned i = 0; i < batches.size(); ++i) {
            const auto& vertices = batches[i].vertices;
            if (vertices.empty()) continue;
            auto draw = materials[i];
            draw.first = static_cast<unsigned>(plan.vertices.size());
            draw.count = static_cast<unsigned>(vertices.size());
            plan.draws.push_back(draw);
            plan.vertices.insert(plan.vertices.end(), vertices.begin(), vertices.end());
        }
        return plan;
    }

    // Alpha particles can overlap across emitters. Sort globally, then coalesce contiguous runs.
    std::vector<Triangle> triangles;
    triangles.reserve(count / 3);
    for (unsigned i = 0; i < batches.size(); ++i) {
        const auto& vertices = batches[i].vertices;
        for (unsigned j = 0; j < vertices.size(); j += 3) {
            auto* first = vertices.data() + j;
            triangles.push_back({first, i, projected_depth(first, snapshot.view_projection)});
        }
    }
    std::ranges::stable_sort(triangles, std::greater{}, &Triangle::depth);
    unsigned last = max_batches;
    for (const auto& triangle : triangles) {
        if (last != triangle.batch) {
            last = triangle.batch;
            plan.draws.push_back(materials[last]);
            plan.draws.back().first = static_cast<unsigned>(plan.vertices.size());
        }
        plan.vertices.insert(plan.vertices.end(), triangle.first, triangle.first + 3);
        plan.draws.back().count += 3;
    }
    return plan;
}

struct GlowTargets {
    ComPtr<ID3D12DescriptorHeap> rtvs;
    std::array<Resource, glow_levels> images;
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, glow_levels> views;
    std::array<D3D12_VIEWPORT, glow_levels> sizes;

    GlowTargets(ID3D12Device* device, unsigned width, unsigned height)
    {
        rtvs = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, glow_levels);
        constexpr D3D12_CLEAR_VALUE black{hdr};
        for (unsigned i = 0; i < glow_levels; ++i) {
            images[i] = create_resource(device, texture(width, height, hdr, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
                D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_HEAP_TYPE_DEFAULT, &black);
            views[i] = cpu_descriptor(device, rtvs.Get(), i);
            device->CreateRenderTargetView(images[i].Get(), nullptr, views[i]);
            sizes[i] = {0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
            width = (width + 1) / 2;
            height = (height + 1) / 2;
        }
    }
};

}

struct Dx12Vfx::Pipeline {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> state, lighting, glowing, downsample, composite;
    std::map<Texture, Resource> textures;
    std::shared_ptr<GlowTargets> glow;

    Pipeline(ID3D12Device* device, DXGI_FORMAT target, double& compile_ms)
    {
        std::array<D3D12_ROOT_PARAMETER, 5> parameters{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[1].Constants = {1, 0, sizeof(Material) / 4};
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        std::array<D3D12_DESCRIPTOR_RANGE, 3> ranges{};
        for (unsigned i = 0; i < ranges.size(); ++i) {
            ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 0, 0};
            auto& table = parameters[2 + i];
            table.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            table.DescriptorTable = {1, &ranges[i]};
            table.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.MaxAnisotropy = 1;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        auto clamp = sampler;
        clamp.ShaderRegister = 1;
        clamp.AddressU = clamp.AddressV = clamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        root = root_signature(device, parameters, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            std::array{sampler, clamp});
        const D3D12_INPUT_ELEMENT_DESC inputs[]{
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(RenderVfxVertex, position)},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(RenderVfxVertex, uv)},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(RenderVfxVertex, color)},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(RenderVfxVertex, age)},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(RenderVfxVertex, normal)},
        };
        const auto vertex = compile(vfx_shader, "vfx_vertex", "vs_5_1", compile_ms);
        const auto pixel = compile(vfx_shader, "vfx_pixel", "ps_5_1", compile_ms);
        auto desc = pipeline_desc(root.Get(), vertex.Get(), pixel.Get());
        desc.InputLayout = {inputs, static_cast<UINT>(std::size(inputs))};
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = target;
        desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        auto& blend = desc.BlendState.RenderTarget[0];
        blend.BlendEnable = TRUE;
        blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN |
            D3D12_COLOR_WRITE_ENABLE_BLUE;
        check(device, device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&state)),
            "create effect graphics pipeline", "E_DX12_PSO");
        const auto bright = compile(vfx_shader, "vfx_glow_pixel", "ps_5_1", compile_ms);
        auto emissive = desc;
        emissive.PS = {bright->GetBufferPointer(), bright->GetBufferSize()};
        emissive.NumRenderTargets = 2;
        emissive.RTVFormats[1] = hdr;
        check(device, device->CreateGraphicsPipelineState(&emissive, IID_PPV_ARGS(&glowing)),
            "create effect highlight pipeline", "E_DX12_PSO");
        const auto screen = compile(vfx_shader, "screen_vertex", "vs_5_1", compile_ms);
        const auto spill = compile(vfx_shader, "light_pixel", "ps_5_1", compile_ms);
        desc.InputLayout = {};
        desc.VS = {screen->GetBufferPointer(), screen->GetBufferSize()};
        desc.PS = {spill->GetBufferPointer(), spill->GetBufferSize()};
        check(device, device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lighting)),
            "create local effect lighting pipeline", "E_DX12_PSO");
        desc.DSVFormat = DXGI_FORMAT_UNKNOWN;
        desc.DepthStencilState.DepthEnable = FALSE;
        const auto merge = compile(vfx_shader, "composite_glow", "ps_5_1", compile_ms);
        desc.PS = {merge->GetBufferPointer(), merge->GetBufferSize()};
        check(device, device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&composite)),
            "create effect bloom pipeline", "E_DX12_PSO");
        const auto reduce = compile(vfx_shader, "downsample", "ps_5_1", compile_ms);
        desc.PS = {reduce->GetBufferPointer(), reduce->GetBufferSize()};
        desc.BlendState.RenderTarget[0].BlendEnable = FALSE;
        desc.RTVFormats[0] = hdr;
        check(device, device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&downsample)),
            "create effect downsample pipeline", "E_DX12_PSO");
    }
};

struct Dx12Vfx::Work {
    ComPtr<ID3D12DescriptorHeap> srvs, dsv;
    Resource vertices, camera;
    std::shared_ptr<const GlowTargets> glow;
    ID3D12Resource* depth{};
    std::vector<TextureUpload> textures;
    std::vector<Draw> draws;
    bool has_lights{};
    D3D12_VERTEX_BUFFER_VIEW view{};
    UINT stride{};

    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned index) const
    {
        auto handle = srvs->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(stride) * index;
        return handle;
    }
};

void Dx12Vfx::prepare(ID3D12Device* device, DXGI_FORMAT target, ID3D12Resource* depth,
                      const RenderSnapshot& snapshot, std::shared_ptr<Work>& slot, double& compile_ms)
{
    if (snapshot.vfx.empty() && snapshot.vfx_lights.empty()) {
        slot.reset();
        if (pipeline_) pipeline_->textures.clear();
        return;
    }
    auto plan = plan_frame(snapshot);
    if (plan.vertices.empty() && !plan.camera.light_count) {
        slot.reset();
        return;
    }
    if (!pipeline_) pipeline_ = std::make_shared<Pipeline>(device, target, compile_ms);
    if (!slot) slot = std::make_shared<Work>();
    auto& work = *slot;
    work.has_lights = plan.camera.light_count != 0;
    upload_bytes(device, work.camera, std::as_bytes(std::span{&plan.camera, 1}));
    work.depth = depth;
    work.draws = std::move(plan.draws);
    if (!plan.vertices.empty()) {
        upload_bytes(device, work.vertices, std::as_bytes(std::span{plan.vertices}));
        work.view = {work.vertices->GetGPUVirtualAddress(), static_cast<UINT>(plan.vertices.size() * sizeof(RenderVfxVertex)),
            sizeof(RenderVfxVertex)};
    }

    const auto required = static_cast<unsigned>(plan.descriptors.size()) + texture_base;
    if (!work.srvs || work.srvs->GetDesc().NumDescriptors < required)
        work.srvs = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, required, true);
    if (!work.dsv) work.dsv = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1);
    work.stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_DEPTH_STENCIL_VIEW_DESC read_depth{DXGI_FORMAT_D32_FLOAT, D3D12_DSV_DIMENSION_TEXTURE2D,
        D3D12_DSV_FLAG_READ_ONLY_DEPTH};
    device->CreateDepthStencilView(depth, &read_depth, work.dsv->GetCPUDescriptorHandleForHeapStart());
    create_srv(device, nullptr, rgba, cpu_descriptor(device, work.srvs.Get(), 0));
    create_srv(device, depth, DXGI_FORMAT_R32_FLOAT, cpu_descriptor(device, work.srvs.Get(), 1));
    work.glow.reset();
    if (plan.glow && !work.draws.empty()) {
        const auto extent = depth->GetDesc();
        auto& glow = pipeline_->glow;
        if (!glow || glow->sizes[0].Width != extent.Width || glow->sizes[0].Height != extent.Height)
            glow = std::make_shared<GlowTargets>(device, static_cast<unsigned>(extent.Width), extent.Height);
        work.glow = glow;
        for (unsigned i = 0; i < glow_levels; ++i)
            create_srv(device, glow->images[i].Get(), hdr, cpu_descriptor(device, work.srvs.Get(), 2 + i));
    }
    work.textures.clear();
    std::map<Texture, Resource> cache;
    for (const auto& [image, index] : plan.descriptors) {
        TextureUpload upload;
        if (const auto item = pipeline_->textures.find(image); item != pipeline_->textures.end()) {
            upload.resource = item->second;
        } else {
            const auto desc = texture(image->width, image->height, rgba, D3D12_RESOURCE_FLAG_NONE);
            const auto pixels = std::as_bytes(std::span{image->rgba});
            upload = upload_texture(device, desc, std::span{&pixels, 1}, 4);
        }
        create_srv(device, upload.resource.Get(), rgba, cpu_descriptor(device, work.srvs.Get(), index));
        cache.emplace(image, upload.resource);
        work.textures.push_back(std::move(upload));
    }
    pipeline_->textures = std::move(cache);
}

void Dx12Vfx::record(const Work& work, ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE target) const
{
    for (const auto& texture : work.textures) if (texture.staging) record_upload(texture, commands);
    const auto dsv = work.dsv->GetCPUDescriptorHandleForHeapStart();
    transition(commands, work.depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, depth_read);
    commands->OMSetRenderTargets(1, &target, FALSE, &dsv);
    ID3D12DescriptorHeap* heaps[]{work.srvs.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetGraphicsRootSignature(pipeline_->root.Get());
    commands->SetGraphicsRootConstantBufferView(0, work.camera->GetGPUVirtualAddress());
    commands->SetGraphicsRootDescriptorTable(4, work.gpu(1));
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (work.has_lights) {
        commands->SetPipelineState(pipeline_->lighting.Get());
        commands->DrawInstanced(3, 1, 0, 0);
    }
    if (!work.draws.empty()) {
        if (work.glow) {
            const D3D12_CPU_DESCRIPTOR_HANDLE targets[]{target, work.glow->views[0]};
            commands->OMSetRenderTargets(2, targets, FALSE, &dsv);
            constexpr float black[4]{};
            commands->ClearRenderTargetView(targets[1], black, 0, nullptr);
        }
        commands->SetPipelineState((work.glow ? pipeline_->glowing : pipeline_->state).Get());
        commands->IASetVertexBuffers(0, 1, &work.view);
    }
    for (const auto& draw : work.draws) {
        commands->SetGraphicsRoot32BitConstants(1, sizeof(Material) / 4, &draw.material, 0);
        commands->SetGraphicsRootDescriptorTable(2, work.gpu(draw.sprite));
        commands->SetGraphicsRootDescriptorTable(3, work.gpu(draw.noise));
        commands->DrawInstanced(draw.count, 1, draw.first, 0);
    }
    transition(commands, work.depth, depth_read, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    if (work.glow) {
        // Only transparent highlights enter the blur, so ordinary scene brightness cannot trigger bloom.
        const auto& glow = *work.glow;
        constexpr auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET, srv = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        for (unsigned i = 0; i < glow_levels; ++i) {
            const bool last = i + 1 == glow_levels;
            const auto out = last ? target : glow.views[i + 1];
            commands->OMSetRenderTargets(1, &out, FALSE, nullptr);
            commands->RSSetViewports(1, &glow.sizes[last ? 0 : i + 1]);
            commands->SetPipelineState((last ? pipeline_->composite : pipeline_->downsample).Get());
            transition(commands, glow.images[i].Get(), rt, srv);
            commands->SetGraphicsRootDescriptorTable(2, work.gpu(2 + i));
            commands->DrawInstanced(3, 1, 0, 0);
            transition(commands, glow.images[i].Get(), srv, rt);
        }
    }
}

}
