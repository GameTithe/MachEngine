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

    unsigned slot(const Texture& image)
    {
        if (!image) return 0;
        // Slots 0 and 1 are the null sprite and the current opaque depth map.
        const auto [entry, added] = descriptors.try_emplace(image, static_cast<unsigned>(descriptors.size()) + 2);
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
        for (const auto& v : batch.vertices) {
            if (!finite(v.position) || !finite(v.uv) || !finite(v.color) || !finite(v.normal) ||
                !std::isfinite(v.age) || !std::isfinite(v.seed))
                fail("E_RENDER_VFX", "Effect vertex contains a non-finite value");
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

}

struct Dx12Vfx::Pipeline {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> state, lighting;
    std::map<Texture, Resource> textures;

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
        root = root_signature(device, parameters, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            std::span{&sampler, 1});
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
        const auto screen = compile(vfx_shader, "screen_vertex", "vs_5_1", compile_ms);
        const auto spill = compile(vfx_shader, "light_pixel", "ps_5_1", compile_ms);
        desc.InputLayout = {};
        desc.VS = {screen->GetBufferPointer(), screen->GetBufferSize()};
        desc.PS = {spill->GetBufferPointer(), spill->GetBufferSize()};
        check(device, device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&lighting)),
            "create local effect lighting pipeline", "E_DX12_PSO");
    }
};

struct Dx12Vfx::Work {
    ComPtr<ID3D12DescriptorHeap> srvs, dsv;
    Resource vertices, camera;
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

    const auto required = static_cast<unsigned>(plan.descriptors.size()) + 2;
    if (!work.srvs || work.srvs->GetDesc().NumDescriptors < required)
        work.srvs = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, required, true);
    if (!work.dsv) work.dsv = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1);
    work.stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const D3D12_DEPTH_STENCIL_VIEW_DESC read_depth{DXGI_FORMAT_D32_FLOAT, D3D12_DSV_DIMENSION_TEXTURE2D,
        D3D12_DSV_FLAG_READ_ONLY_DEPTH};
    device->CreateDepthStencilView(depth, &read_depth, work.dsv->GetCPUDescriptorHandleForHeapStart());
    create_srv(device, nullptr, rgba, cpu_descriptor(device, work.srvs.Get(), 0));
    create_srv(device, depth, DXGI_FORMAT_R32_FLOAT, cpu_descriptor(device, work.srvs.Get(), 1));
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
        commands->SetPipelineState(pipeline_->state.Get());
        commands->IASetVertexBuffers(0, 1, &work.view);
    }
    for (const auto& draw : work.draws) {
        commands->SetGraphicsRoot32BitConstants(1, sizeof(Material) / 4, &draw.material, 0);
        commands->SetGraphicsRootDescriptorTable(2, work.gpu(draw.sprite));
        commands->SetGraphicsRootDescriptorTable(3, work.gpu(draw.noise));
        commands->DrawInstanced(draw.count, 1, draw.first, 0);
    }
    transition(commands, work.depth, depth_read, D3D12_RESOURCE_STATE_DEPTH_WRITE);
}

}
