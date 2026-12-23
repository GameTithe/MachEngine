#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "engine/render/dx12_scene.hpp"
#include "engine/contracts/primitive_mesh.hpp"
#include "engine/render/dx12_scene_shaders.hpp"
#include "engine/render/toon_material.hpp"

#include <d3d12shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <span>
#include <utility>

namespace maha::render {
namespace {

using Microsoft::WRL::ComPtr;
using namespace contracts;
using Resource = ComPtr<ID3D12Resource>;
constexpr DXGI_FORMAT linear_color = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT output_color = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr DXGI_FORMAT mask_format = DXGI_FORMAT_R16G16_UINT;
constexpr unsigned shadow_size = 512;
constexpr unsigned material_textures = 5;
constexpr unsigned srv_per_draw = 9;
constexpr unsigned samplers_per_draw = 6;
constexpr unsigned resolve_srv_count = 4;
constexpr unsigned max_draws = 256;
constexpr unsigned skin_group = 64;
constexpr float scene_background[4]{0.07F, 0.10F, 0.16F, 1.0F};
constexpr float clear_normal[4]{0, 0, 1, 0};

[[noreturn]] void fail(std::string code, std::string message, std::string path = {})
{
    throw Dx12Failure{{std::move(code), std::move(message), std::move(path)}};
}

void check(ID3D12Device* device, HRESULT status, std::string_view operation, const char* code = "E_DX12")
{
    if (SUCCEEDED(status)) return;
    const auto removed = device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        fail("E_DX12_DEVICE_REMOVED", std::string(operation) + " failed at device removal " + std::to_string(removed));
    }
    fail(code, std::string(operation) + " failed with HRESULT " + std::to_string(status));
}

D3D12_RESOURCE_DESC buffer(UINT64 bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN,
            {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
}

D3D12_RESOURCE_DESC texture(unsigned w, unsigned h, DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags,
                            UINT16 mip_count = 1)
{
    return {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, w, h, 1, mip_count, format, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
}

Resource create_resource(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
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

ComPtr<ID3D12DescriptorHeap> descriptor_heap(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                            unsigned count, bool visible = false)
{
    D3D12_DESCRIPTOR_HEAP_DESC desc{type, count, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
        : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device, device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "allocate scene descriptor heap");
    return heap;
}

D3D12_CPU_DESCRIPTOR_HANDLE cpu_descriptor(ID3D12Device* device, ID3D12DescriptorHeap* heap, unsigned index)
{
    auto handle = heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * device->GetDescriptorHandleIncrementSize(heap->GetDesc().Type);
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE gpu_descriptor(ID3D12Device* device, ID3D12DescriptorHeap* heap, unsigned index)
{
    auto handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<UINT64>(index) * device->GetDescriptorHandleIncrementSize(heap->GetDesc().Type);
    return handle;
}

ComPtr<ID3DBlob> compile(std::string_view source, const char* entry, const char* target, double& compile_ms)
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

ComPtr<ID3D12RootSignature> root_signature(ID3D12Device* device, std::span<const D3D12_ROOT_PARAMETER> params,
                                          D3D12_ROOT_SIGNATURE_FLAGS flags)
{
    D3D12_ROOT_SIGNATURE_DESC desc{static_cast<UINT>(params.size()), params.data(), 0, nullptr, flags};
    ComPtr<ID3DBlob> serialized, errors;
    check(device, D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
        "serialize scene root signature", "E_DX12_SHADER_LAYOUT");
    ComPtr<ID3D12RootSignature> result;
    check(device, device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
        IID_PPV_ARGS(&result)), "create scene root signature", "E_DX12_PSO");
    return result;
}

struct DrawConstants {
    std::array<float, 16> world_to_clip, world_to_light, normal_transform, object_to_world;
    std::array<float, 4> base_color, tint, emission_and_cutoff, surface;
    std::array<std::uint32_t, 4> uv_sets, material_flags;
    std::array<float, 4> auxiliary;
    std::array<float, 4> camera_exposure, light_direction_lux, toon_thresholds0, toon_thresholds1, toon_shadow, object_and_style;
};

static_assert(sizeof(RenderVertex) == 104);
static_assert(sizeof(DrawConstants) == 464);

const std::array<D3D12_INPUT_ELEMENT_DESC, 8> inputs{{
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(RenderVertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(RenderVertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(RenderVertex, tangent), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(RenderVertex, uv0), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(RenderVertex, uv1), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, offsetof(RenderVertex, joints), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(RenderVertex, weights), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
    {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(RenderVertex, color), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
}};

void verify_shader(ID3DBlob* bytecode, bool vertex, bool require_full_input, unsigned outputs)
{
    ComPtr<ID3D12ShaderReflection> reflection;
    if (FAILED(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(&reflection)))) {
        fail("E_DX12_SHADER_LAYOUT", "Scene shader reflection failed");
    }
    D3D12_SHADER_DESC desc{};
    if (FAILED(reflection->GetDesc(&desc)) || (require_full_input && desc.InputParameters != inputs.size())
        || (!vertex && desc.OutputParameters != outputs)) {
        fail("E_DX12_SHADER_LAYOUT", "Scene shader stage signature does not match the pass");
    }
    bool constants{};
    for (unsigned i = 0; i < desc.BoundResources; ++i) {
        D3D12_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDesc(i, &binding)) || binding.Space != 0 || binding.BindCount != 1) {
            fail("E_DX12_SHADER_LAYOUT", "Scene shader has an unsupported binding range");
        }
        if (binding.Type == D3D_SIT_CBUFFER && binding.BindPoint == 0 && std::string_view(binding.Name) == "DrawParameters") {
            constants = true;
        } else if (vertex || !((binding.Type == D3D_SIT_TEXTURE && binding.BindPoint < srv_per_draw
            && binding.Dimension == (binding.BindPoint == 6 || binding.BindPoint == 7
                ? D3D_SRV_DIMENSION_TEXTURECUBE : D3D_SRV_DIMENSION_TEXTURE2D))
            || (binding.Type == D3D_SIT_SAMPLER && binding.BindPoint < samplers_per_draw))) {
            fail("E_DX12_SHADER_LAYOUT", "Scene shader uses a register outside the material layout", binding.Name);
        }
    }
    if (constants) {
        auto* buffer = reflection->GetConstantBufferByName("DrawParameters");
        D3D12_SHADER_BUFFER_DESC buffer_desc{};
        constexpr std::array variables{"world_to_clip", "world_to_light", "normal_transform", "object_to_world",
            "base_color", "tint", "emission_and_cutoff", "surface", "uv_sets", "material_flags", "auxiliary",
            "camera_exposure", "light_direction_lux", "toon_thresholds0", "toon_thresholds1", "toon_shadow", "object_and_style"};
        if (FAILED(buffer->GetDesc(&buffer_desc)) || buffer_desc.Size != sizeof(DrawConstants)
            || buffer_desc.Variables != variables.size()) {
            fail("E_DX12_SHADER_LAYOUT", "DrawParameters size or field count does not match the CPU packet");
        }
        for (unsigned i = 0; i < variables.size(); ++i) {
            auto* variable = buffer->GetVariableByName(variables[i]);
            D3D12_SHADER_VARIABLE_DESC field{};
            D3D12_SHADER_TYPE_DESC type{};
            const bool matrix = i < 4;
            const unsigned offset = matrix ? i * 64 : 256 + (i - 4) * 16;
            if (FAILED(variable->GetDesc(&field)) || FAILED(variable->GetType()->GetDesc(&type))
                || field.StartOffset != offset || field.Size != (matrix ? 64 : 16)
                || type.Class != (matrix ? D3D_SVC_MATRIX_ROWS : D3D_SVC_VECTOR)
                || type.Type != (i == 8 || i == 9 ? D3D_SVT_UINT : D3D_SVT_FLOAT)) {
                fail("E_DX12_SHADER_LAYOUT", "DrawParameters field does not match the CPU packet", variables[i]);
            }
        }
    } else if (vertex) {
        fail("E_DX12_SHADER_LAYOUT", "Scene vertex shader requires DrawParameters");
    }
    if (vertex) {
        for (unsigned i = 0; i < desc.InputParameters; ++i) {
            D3D12_SIGNATURE_PARAMETER_DESC input{};
            if (FAILED(reflection->GetInputParameterDesc(i, &input))) fail("E_DX12_SHADER_LAYOUT", "Cannot reflect a vertex input");
            const auto match = std::ranges::find_if(inputs, [&](const auto& expected) {
                return std::string_view(expected.SemanticName) == input.SemanticName && expected.SemanticIndex == input.SemanticIndex;
            });
            if (match == inputs.end() || input.ComponentType != (match->Format == DXGI_FORMAT_R32G32B32A32_UINT
                ? D3D_REGISTER_COMPONENT_UINT32 : D3D_REGISTER_COMPONENT_FLOAT32)) {
                fail("E_DX12_SHADER_LAYOUT", "Scene vertex input does not match RenderVertex", input.SemanticName);
            }
            const auto mask = match->Format == DXGI_FORMAT_R32G32_FLOAT ? 3 : match->Format == DXGI_FORMAT_R32G32B32_FLOAT ? 7 : 15;
            if (input.Mask != mask) fail("E_DX12_SHADER_LAYOUT", "Scene vertex input has incorrect width", input.SemanticName);
        }
    }
}

D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc(ID3D12RootSignature* root, ID3DBlob* vertex, ID3DBlob* pixel)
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

struct Programs {
    CompiledGraph graph;
    ComPtr<ID3D12RootSignature> material_root, resolve_root, skin_root;
    std::array<ComPtr<ID3D12PipelineState>, 3> geometry, shadow;
    ComPtr<ID3D12PipelineState> resolve, skin;
    bool requires_ibl{};
    bool requires_toon{};
};

struct CachedStyle {
    RenderGraph graph;
    std::string material, resolve;
    std::shared_ptr<const Programs> programs;

    bool matches(const RenderGraph& candidate, SceneStyleShaders style) const
    {
        return programs && programs->requires_ibl == style.requires_ibl && programs->requires_toon == style.requires_toon
            && material == style.material && resolve == style.resolve && graph == candidate;
    }
};

CompiledGraph validate_scene_graph(const RenderGraph& graph)
{
    auto compiled = compile_graph(graph);
    if (!compiled) throw Dx12Failure{compiled.error()};
    const auto expected = scene_render_graph();
    if (graph.passes.size() != expected.passes.size() || graph.resources.size() != expected.resources.size()) {
        fail("E_RENDER_GRAPH_LAYOUT", "Scene program requires its declared targets and passes");
    }
    for (const auto& resource : expected.resources) {
        if (std::ranges::find(graph.resources, resource) == graph.resources.end()) {
            fail("E_RENDER_GRAPH_LAYOUT", "Scene program resource layout differs", resource.name);
        }
    }
    for (const auto& pass : expected.passes) {
        const auto found = std::ranges::find(graph.passes, pass.name, &GraphPass::name);
        if (found == graph.passes.end() || found->uses != pass.uses
            || !std::ranges::all_of(pass.after, [&](const auto& parent) {
                return std::ranges::find(found->after, parent) != found->after.end();
            })) {
            fail("E_RENDER_GRAPH_LAYOUT", "Scene program pass layout differs", pass.name);
        }
    }
    return std::move(*compiled);
}

std::string shader_with_section(std::string_view shader, std::string_view start, std::string_view end,
    std::string_view section)
{
    if (section.empty()) return std::string(shader);
    const auto from = shader.find(start) + start.size();
    const auto to = shader.find(end, from);
    std::string result(shader.substr(0, from));
    result += '\n';
    result += section;
    result += '\n';
    result += shader.substr(to);
    return result;
}

void verify_resolve(ID3DBlob* bytecode)
{
    ComPtr<ID3D12ShaderReflection> reflection;
    D3D12_SHADER_DESC desc{};
    if (FAILED(D3DReflect(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), IID_PPV_ARGS(&reflection)))
        || FAILED(reflection->GetDesc(&desc)) || desc.OutputParameters != 1) {
        fail("E_DX12_SHADER_LAYOUT", "SDR resolve shader has an invalid output layout");
    }
    for (unsigned i = 0; i < desc.BoundResources; ++i) {
        D3D12_SHADER_INPUT_BIND_DESC binding{};
        if (FAILED(reflection->GetResourceBindingDesc(i, &binding)) || binding.Space != 0 || binding.BindCount != 1) {
            fail("E_DX12_SHADER_LAYOUT", "SDR resolve shader has an unsupported binding range");
        }
        if (binding.Type == D3D_SIT_TEXTURE && binding.BindPoint < resolve_srv_count
            && binding.Dimension == D3D_SRV_DIMENSION_TEXTURE2D) continue;
        if (binding.Type == D3D_SIT_CBUFFER && binding.BindPoint == 0
            && std::string_view(binding.Name) == "ResolveParameters") {
            D3D12_SHADER_BUFFER_DESC constants{};
            if (SUCCEEDED(reflection->GetConstantBufferByName(binding.Name)->GetDesc(&constants))
                && constants.Size == 16 && constants.Variables == 1) continue;
        }
        fail("E_DX12_SHADER_LAYOUT", "SDR resolve shader uses a register outside the output layout", binding.Name);
    }
}

std::shared_ptr<Programs> create_programs(ID3D12Device* device, const RenderGraph& graph, std::string_view source,
    SceneStyleShaders style, double& compile_ms)
{
    auto result = std::make_shared<Programs>();
    result->graph = validate_scene_graph(graph);
    result->requires_ibl = style.requires_ibl;
    result->requires_toon = style.requires_toon;
    auto styled = shader_with_section(scene_shader, "// MAHA_SURFACE_START", "// MAHA_SURFACE_END", style.material);
    if (style.requires_toon) styled.insert(0, "#define MAHA_OBJECT_MASK 1\n");
    if (source.empty()) source = styled;
    const auto color_targets = style.requires_toon ? 3u : 2u;
    const auto vertex = compile(source, "geometry_vertex", "vs_5_1", compile_ms);
    const auto pixel = compile(source, "geometry_pixel", "ps_5_1", compile_ms);
    const auto shadow_vertex = compile(source, "shadow_vertex", "vs_5_1", compile_ms);
    const auto shadow_pixel = compile(source, "shadow_pixel", "ps_5_1", compile_ms);
    verify_shader(vertex.Get(), true, true, 0);
    verify_shader(pixel.Get(), false, false, color_targets);
    verify_shader(shadow_vertex.Get(), true, false, 0);
    verify_shader(shadow_pixel.Get(), false, false, 0);
    const D3D12_DESCRIPTOR_RANGE resources{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, srv_per_draw, 0, 0, 0};
    const D3D12_DESCRIPTOR_RANGE samplers{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, samplers_per_draw, 0, 0, 0};
    std::array<D3D12_ROOT_PARAMETER, 3> material{};
    material[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    material[0].Descriptor = {0, 0};
    material[1].ParameterType = material[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    material[1].DescriptorTable = {1, &resources};
    material[2].DescriptorTable = {1, &samplers};
    material[1].ShaderVisibility = material[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    result->material_root = root_signature(device, material, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

    auto scene = pipeline_desc(result->material_root.Get(), vertex.Get(), pixel.Get());
    scene.InputLayout = {inputs.data(), static_cast<UINT>(inputs.size())};
    scene.NumRenderTargets = color_targets;
    scene.RTVFormats[0] = scene.RTVFormats[1] = linear_color;
    if (style.requires_toon) scene.RTVFormats[2] = mask_format;
    scene.DSVFormat = depth_format;
    scene.DepthStencilState.DepthEnable = TRUE;
    auto shadow = scene;
    shadow.VS = {shadow_vertex->GetBufferPointer(), shadow_vertex->GetBufferSize()};
    shadow.PS = {shadow_pixel->GetBufferPointer(), shadow_pixel->GetBufferSize()};
    shadow.NumRenderTargets = 0;
    shadow.RTVFormats[0] = shadow.RTVFormats[1] = shadow.RTVFormats[2] = DXGI_FORMAT_UNKNOWN;
    // At grazing angles the depth at a texel center can differ from the receiver on the same plane.
    shadow.RasterizerState.SlopeScaledDepthBias = 1.0f;
    shadow.RasterizerState.DepthBiasClamp = 0.006f;
    for (unsigned i = 0; i < result->geometry.size(); ++i) {
        scene.RasterizerState.CullMode = shadow.RasterizerState.CullMode = i == 0 ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK;
        scene.RasterizerState.FrontCounterClockwise = shadow.RasterizerState.FrontCounterClockwise = i == 2;
        check(device, device->CreateGraphicsPipelineState(&scene, IID_PPV_ARGS(&result->geometry[i])),
            "create scene graphics pipeline", "E_DX12_PSO");
        check(device, device->CreateGraphicsPipelineState(&shadow, IID_PPV_ARGS(&result->shadow[i])),
            "create shadow graphics pipeline", "E_DX12_PSO");
    }

    const D3D12_DESCRIPTOR_RANGE resolve_inputs{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, resolve_srv_count, 0, 0, 0};
    std::array<D3D12_ROOT_PARAMETER, 2> resolve_parameters{};
    resolve_parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    resolve_parameters[0].DescriptorTable = {1, &resolve_inputs};
    resolve_parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    resolve_parameters[1].Constants = {0, 0, 4};
    resolve_parameters[0].ShaderVisibility = resolve_parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    result->resolve_root = root_signature(device, resolve_parameters, D3D12_ROOT_SIGNATURE_FLAG_NONE);
    const auto resolve_source = shader_with_section(scene_resolve_shader, "// MAHA_RESOLVE_START", "// MAHA_RESOLVE_END", style.resolve);
    const auto resolve_vs = compile(resolve_source, "resolve_vertex", "vs_5_1", compile_ms);
    const auto resolve_ps = compile(resolve_source, "resolve_pixel", "ps_5_1", compile_ms);
    verify_resolve(resolve_ps.Get());
    auto resolve = pipeline_desc(result->resolve_root.Get(), resolve_vs.Get(), resolve_ps.Get());
    resolve.NumRenderTargets = 1;
    resolve.RTVFormats[0] = output_color;
    check(device, device->CreateGraphicsPipelineState(&resolve, IID_PPV_ARGS(&result->resolve)),
        "create SDR resolve pipeline", "E_DX12_PSO");

    std::array<D3D12_ROOT_PARAMETER, 4> skin{};
    skin[0].ParameterType = skin[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    skin[0].Descriptor = {0, 0};
    skin[1].Descriptor = {1, 0};
    skin[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    skin[2].Descriptor = {0, 0};
    skin[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    skin[3].Constants = {0, 0, 1};
    result->skin_root = root_signature(device, skin, D3D12_ROOT_SIGNATURE_FLAG_NONE);
    const auto skin_cs = compile(scene_skin_shader, "skin", "cs_5_1", compile_ms);
    D3D12_COMPUTE_PIPELINE_STATE_DESC compute{};
    compute.pRootSignature = result->skin_root.Get();
    compute.CS = {skin_cs->GetBufferPointer(), skin_cs->GetBufferSize()};
    check(device, device->CreateComputePipelineState(&compute, IID_PPV_ARGS(&result->skin)),
        "create skinning pipeline", "E_DX12_PSO");
    return result;
}

struct Targets {
    unsigned width, height;
    Resource hdr, normal, mask, depth, shadow;
    ComPtr<ID3D12DescriptorHeap> rtvs, dsvs;
};

Targets create_targets(ID3D12Device* device, unsigned width, unsigned height)
{
    Targets result{width, height};
    result.rtvs = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3);
    result.dsvs = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 2);
    D3D12_CLEAR_VALUE color{};
    color.Format = linear_color;
    std::copy_n(scene_background, 4, color.Color);
    result.hdr = create_resource(device, texture(width, height, linear_color, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
        D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_HEAP_TYPE_DEFAULT, &color);
    std::copy_n(clear_normal, 4, color.Color);
    result.normal = create_resource(device, texture(width, height, linear_color, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
        D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_HEAP_TYPE_DEFAULT, &color);
    color = {};
    color.Format = mask_format;
    result.mask = create_resource(device, texture(width, height, mask_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
        D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_HEAP_TYPE_DEFAULT, &color);
    device->CreateRenderTargetView(result.hdr.Get(), nullptr, cpu_descriptor(device, result.rtvs.Get(), 0));
    device->CreateRenderTargetView(result.normal.Get(), nullptr, cpu_descriptor(device, result.rtvs.Get(), 1));
    device->CreateRenderTargetView(result.mask.Get(), nullptr, cpu_descriptor(device, result.rtvs.Get(), 2));
    D3D12_CLEAR_VALUE depth{depth_format};
    depth.DepthStencil = {1, 0};
    constexpr auto depth_flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    result.depth = create_resource(device, texture(width, height, DXGI_FORMAT_R32_TYPELESS, depth_flags),
        D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_HEAP_TYPE_DEFAULT, &depth);
    result.shadow = create_resource(device, texture(shadow_size, shadow_size, DXGI_FORMAT_R32_TYPELESS, depth_flags),
        D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_HEAP_TYPE_DEFAULT, &depth);
    const D3D12_DEPTH_STENCIL_VIEW_DESC desc{depth_format, D3D12_DSV_DIMENSION_TEXTURE2D};
    device->CreateDepthStencilView(result.depth.Get(), &desc, cpu_descriptor(device, result.dsvs.Get(), 0));
    device->CreateDepthStencilView(result.shadow.Get(), &desc, cpu_descriptor(device, result.dsvs.Get(), 1));
    return result;
}

struct Geometry {
    Resource vertices, indices;
    std::uint32_t highest_joint{};
};
using GeometryKey = std::pair<std::shared_ptr<const RenderAsset>, unsigned>;
using GeometryCache = std::map<GeometryKey, Geometry>;

struct GpuDraw {
    Resource vertices, indices, constants, palette, skinned;
    unsigned vertex_count{}, index_count{}, rasterizer{};
    bool visible{}, cast_shadows{};
};

struct TextureUpload {
    Resource resource, staging;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layout;
};

struct IblUpload {
    std::shared_ptr<const RenderIbl> source;
    std::array<TextureUpload, 3> maps;
};

void upload_bytes(ID3D12Device* device, Resource& resource, std::span<const std::byte> bytes)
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

bool valid_texture(const RenderTexture& source)
{
    if (source.mips.empty() || source.mips.size() > D3D12_REQ_MIP_LEVELS) return false;
    auto width = source.mips.front().width;
    auto height = source.mips.front().height;
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) return false;
    for (std::size_t i = 0; i < source.mips.size(); ++i) {
        const auto& mip = source.mips[i];
        if (mip.width != width || mip.height != height || mip.rgba.size() != static_cast<std::uint64_t>(width) * height * 4
            || (width == 1 && height == 1 && i + 1 != source.mips.size())) return false;
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
    }
    return true;
}

TextureUpload upload_texture(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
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

TextureUpload upload_texture(ID3D12Device* device, const RenderTexture& source)
{
    const auto& first = source.mips.front();
    const auto format = source.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : output_color;
    const auto desc = texture(first.width, first.height, format, D3D12_RESOURCE_FLAG_NONE,
        static_cast<UINT16>(source.mips.size()));
    std::vector<std::span<const std::byte>> planes;
    for (const auto& mip : source.mips) planes.push_back(std::as_bytes(std::span{mip.rgba}));
    return upload_texture(device, desc, planes, 4);
}

TextureUpload upload_cube(ID3D12Device* device, std::span<const RenderCubeMip> mips)
{
    auto desc = texture(mips.front().size, mips.front().size, DXGI_FORMAT_R32G32B32A32_FLOAT,
        D3D12_RESOURCE_FLAG_NONE, static_cast<UINT16>(mips.size()));
    desc.DepthOrArraySize = 6;
    std::vector<std::span<const std::byte>> planes;
    for (std::size_t face = 0; face < 6; ++face) {
        for (const auto& mip : mips) planes.push_back(std::as_bytes(std::span{mip.faces[face]}));
    }
    return upload_texture(device, desc, planes, sizeof(std::array<float, 4>));
}

void create_srv(ID3D12Device* device, ID3D12Resource* resource, DXGI_FORMAT format,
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

bool min_filter_valid(std::uint32_t filter)
{
    return filter == 0 || filter == 9728 || filter == 9729 || (filter >= 9984 && filter <= 9987);
}

bool wrap_valid(std::uint32_t wrap) { return wrap == 10497 || wrap == 33648 || wrap == 33071; }

D3D12_TEXTURE_ADDRESS_MODE sampler_wrap(std::uint32_t wrap)
{
    if (wrap == 33071) return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    if (wrap == 33648) return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
}

D3D12_SAMPLER_DESC sampler(const RenderTextureBinding& binding)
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

bool finite(std::span<const float> values)
{
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

bool unit_range(std::span<const float> values)
{
    return std::ranges::all_of(values, [](float value) { return value >= 0 && value <= 1; });
}

bool valid_cube(std::span<const RenderCubeMip> mips)
{
    if (mips.empty() || mips.size() > 10 || mips.front().size == 0 || mips.front().size > 512) return false;
    auto side = mips.front().size;
    for (std::size_t i = 0; i < mips.size(); ++i) {
        const auto& mip = mips[i];
        if (mip.size != side || (side == 1 && i + 1 != mips.size())) return false;
        for (const auto& face : mip.faces) {
            if (face.size() != static_cast<std::size_t>(side) * side || !std::ranges::all_of(face, [](const auto& pixel) {
                return finite(pixel) && std::ranges::all_of(pixel, [](float channel) { return channel >= 0; });
            })) return false;
        }
        side = std::max(1u, side / 2);
    }
    return true;
}

bool valid_ibl(const RenderIbl& ibl)
{
    return ibl.brdf_width && ibl.brdf_height && ibl.brdf_width <= 512 && ibl.brdf_height <= 512
        && ibl.brdf_rg.size() == static_cast<std::size_t>(ibl.brdf_width) * ibl.brdf_height
        && std::ranges::all_of(ibl.brdf_rg, [](const auto& pixel) { return unit_range(pixel); })
        && valid_cube(ibl.irradiance) && valid_cube(ibl.prefiltered);
}

std::array<float, 16> float_matrix(const kernel::Mat4& source, const char* code)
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

std::array<std::optional<RenderTextureBinding>, material_textures> bindings(const RenderMaterial& material)
{
    return {material.base_color_texture, material.normal_texture, material.emissive_texture,
        material.metallic_roughness_texture, material.occlusion_texture};
}

void validate_material(const RenderAsset& asset, const RenderMaterial& material)
{
    const std::array scalars{material.metallic, material.roughness, material.normal_scale, material.alpha_cutoff, material.occlusion_strength};
    if (!unit_range(material.base_color) || !unit_range(material.emissive) || !finite(scalars)
        || !unit_range(std::array{material.metallic, material.roughness, material.occlusion_strength})
        || material.alpha_cutoff < 0) {
        fail("E_RENDER_MATERIAL", "Material contains non-finite or out-of-range constants", asset.content_id);
    }
    const auto maps = bindings(material);
    for (std::size_t slot = 0; slot < maps.size(); ++slot) {
        const auto& map = maps[slot];
        if (!map) continue;
        const bool srgb = slot == 0 || slot == 2;
        if (map->texture >= asset.textures.size() || map->uv_set > 1
            || asset.textures[map->texture].srgb != srgb || !valid_texture(asset.textures[map->texture])
            || !min_filter_valid(map->min_filter) || (map->mag_filter && map->mag_filter != 9728 && map->mag_filter != 9729)
            || !wrap_valid(map->wrap_s) || !wrap_valid(map->wrap_t)) {
            fail("E_RENDER_MATERIAL", "Texture layout, sampler or transfer does not match its material binding", asset.content_id);
        }
    }
}

std::uint32_t validate_geometry(const RenderAsset& asset, const RenderPrimitive& primitive)
{
    if (primitive.vertices.empty() || primitive.vertices.size() > 2'000'000 || primitive.indices.empty()
        || primitive.indices.size() > 6'000'000 || primitive.indices.size() % 3 != 0
        || std::ranges::any_of(primitive.indices, [&](auto index) { return index >= primitive.vertices.size(); })) {
        fail("E_RENDER_MESH", "Invalid indexed triangle geometry", asset.content_id);
    }
    std::uint32_t highest_joint{};
    for (const auto& vertex : primitive.vertices) {
        if (!finite(vertex.position) || !finite(vertex.normal) || !finite(vertex.tangent)
            || !finite(vertex.uv0) || !finite(vertex.uv1) || !finite(vertex.color)) {
            fail("E_RENDER_MESH", "Vertex contains non-finite attributes", asset.content_id);
        }
        if (!primitive.skinned) continue;
        double sum{};
        for (unsigned i = 0; i < 4; ++i) {
            const auto weight = vertex.weights[i];
            if (!std::isfinite(weight) || weight < 0 || weight > 1) {
                fail("E_RENDER_PALETTE", "A vertex influence exceeds its weight range", asset.content_id);
            }
            highest_joint = std::max(highest_joint, vertex.joints[i]);
            sum += weight;
        }
        if (std::abs(sum - 1) > 1e-5) fail("E_RENDER_PALETTE", "Skin weights must sum to one", asset.content_id);
    }
    return highest_joint;
}

std::shared_ptr<const RenderAsset> primitive_asset(std::string_view name)
{
    const auto mesh = primitive_mesh(name);
    if (!mesh) fail("E_DX12_MESH", "Unsupported builtin primitive", std::string(name));
    auto result = std::make_shared<RenderAsset>();
    result->content_id = name;
    RenderPrimitive primitive;
    primitive.vertices.reserve(mesh->indices.size());
    primitive.indices.reserve(mesh->indices.size());
    for (std::size_t i = 0; i < mesh->indices.size(); i += 3) {
        const auto& a = mesh->vertices[mesh->indices[i]];
        // The original unlit meshes used inward winding.
        const auto& b = mesh->vertices[mesh->indices[i + 2]];
        const auto& c = mesh->vertices[mesh->indices[i + 1]];
        const std::array u{b.x - a.x, b.y - a.y, b.z - a.z};
        const std::array v{c.x - a.x, c.y - a.y, c.z - a.z};
        const std::array cross{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        const auto length = std::hypot(cross[0], cross[1], cross[2]);
        const auto tangent_length = std::hypot(u[0], u[1], u[2]);
        const std::array normal{cross[0] / length, cross[1] / length, cross[2] / length};
        const std::array tangent{u[0] / tangent_length, u[1] / tangent_length, u[2] / tangent_length, 1.0F};
        for (const auto& point : {a, b, c}) {
            primitive.indices.push_back(static_cast<std::uint32_t>(primitive.vertices.size()));
            primitive.vertices.push_back({{point.x, point.y, point.z}, normal, tangent});
        }
    }
    result->primitives.push_back(std::move(primitive));
    result->materials.push_back(RenderMaterial{.double_sided = true, .toon = RenderToonMaterial{{0.3F, 0.65F}}});
    return result;
}

void transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    commands->ResourceBarrier(1, &barrier);
}

D3D12_RESOURCE_STATES native_state(ResourceState state)
{
    using enum ResourceState;
    switch (state) {
    case common: return D3D12_RESOURCE_STATE_COMMON;
    case render_target: return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case depth_write: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    case shader_read: return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    case unordered_access: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case vertex_buffer: return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
    case copy_source: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case copy_destination: return D3D12_RESOURCE_STATE_COPY_DEST;
    case present: return D3D12_RESOURCE_STATE_PRESENT;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

void viewport(ID3D12GraphicsCommandList* commands, unsigned width, unsigned height)
{
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
}

#ifdef MAHA_DEVELOPMENT_OVERLAY
constexpr std::string_view hud_symbols = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
constexpr std::array<std::array<unsigned char, 7>, hud_symbols.size()> hud_font{{
    {{14, 17, 19, 21, 25, 17, 14}}, {{4, 12, 4, 4, 4, 4, 14}}, {{14, 17, 1, 2, 4, 8, 31}},
    {{30, 1, 1, 14, 1, 1, 30}}, {{2, 6, 10, 18, 31, 2, 2}}, {{31, 16, 16, 30, 1, 1, 30}},
    {{14, 16, 16, 30, 17, 17, 14}}, {{31, 1, 2, 4, 8, 8, 8}}, {{14, 17, 17, 14, 17, 17, 14}},
    {{14, 17, 17, 15, 1, 1, 14}},
    {{14, 17, 17, 31, 17, 17, 17}}, {{30, 17, 17, 30, 17, 17, 30}}, {{14, 17, 16, 16, 16, 17, 14}},
    {{30, 17, 17, 17, 17, 17, 30}}, {{31, 16, 16, 30, 16, 16, 31}}, {{31, 16, 16, 30, 16, 16, 16}},
    {{14, 17, 16, 23, 17, 17, 14}}, {{17, 17, 17, 31, 17, 17, 17}}, {{14, 4, 4, 4, 4, 4, 14}},
    {{7, 2, 2, 2, 2, 18, 12}}, {{17, 18, 20, 24, 20, 18, 17}}, {{16, 16, 16, 16, 16, 16, 31}},
    {{17, 27, 21, 21, 17, 17, 17}}, {{17, 25, 21, 19, 17, 17, 17}}, {{14, 17, 17, 17, 17, 17, 14}},
    {{30, 17, 17, 30, 16, 16, 16}}, {{14, 17, 17, 17, 21, 18, 13}}, {{30, 17, 17, 30, 20, 18, 17}},
    {{15, 16, 16, 14, 1, 1, 30}}, {{31, 4, 4, 4, 4, 4, 4}}, {{17, 17, 17, 17, 17, 17, 14}},
    {{17, 17, 17, 17, 17, 10, 4}}, {{17, 17, 17, 21, 21, 21, 10}}, {{17, 17, 10, 4, 10, 17, 17}},
    {{17, 17, 10, 4, 4, 4, 4}}, {{31, 1, 2, 4, 8, 16, 31}},
}};

void record_debug_overlay(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE target,
                          unsigned width, unsigned height, const RenderDebugOverlay& overlay)
{
    constexpr LONG margin = 8, padding = 6;
    if (width <= 2 * margin || height <= 2 * margin) return;
    const LONG scale = width >= 512 ? 2 : 1;
    const std::array lines{
        "HP " + std::to_string(overlay.player_hp) + "  ENEMY " + std::to_string(overlay.enemy_hp),
        "TICK " + std::to_string(overlay.tick) + "  CD " + std::to_string(overlay.cooldown_ticks),
        "PHASE " + overlay.phase.substr(0, 16),
    };
    std::size_t columns = 0;
    for (const auto& line : lines) columns = std::max(columns, line.size());
    const auto line_width = static_cast<LONG>(columns) * 6 * scale;
    const D3D12_RECT panel{margin, margin,
        std::min(static_cast<LONG>(width) - margin, margin + 2 * padding + line_width),
        std::min(static_cast<LONG>(height) - margin, margin + 2 * padding + 29 * scale)};
    constexpr float panel_color[]{0.035F, 0.05F, 0.08F, 1};
    commands->ClearRenderTargetView(target, panel_color, 1, &panel);

    std::vector<D3D12_RECT> pixels;
    pixels.reserve(columns * lines.size() * 20);
    LONG y = panel.top + padding;
    for (const auto& line : lines) {
        LONG x = panel.left + padding;
        for (const auto c : line) {
            const char letter = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
            const auto index = hud_symbols.find(letter);
            if (x >= panel.right) break;
            if (index != std::string_view::npos) {
                const auto& glyph = hud_font[index];
                for (LONG row = 0; row < 7 && y + row * scale < panel.bottom; ++row) {
                    for (LONG col = 0; col < 5 && x + col * scale < panel.right; ++col) {
                        if ((glyph[row] & (1u << (4 - col))) == 0) continue;
                        const auto left = x + col * scale;
                        const auto top = y + row * scale;
                        pixels.push_back({left, top, std::min(left + scale, panel.right), std::min(top + scale, panel.bottom)});
                    }
                }
            }
            x += 6 * scale;
        }
        y += 10 * scale;
    }
    constexpr float text_color[]{0.87F, 0.94F, 1, 1};
    // Large rectangle clears can fail fast in the driver when recording the HUD.
    constexpr std::size_t clear_batch_size = 16;
    for (std::size_t start = 0; start < pixels.size(); start += clear_batch_size) {
        const auto count = std::min(clear_batch_size, pixels.size() - start);
        commands->ClearRenderTargetView(target, text_color, static_cast<UINT>(count), pixels.data() + start);
    }
}
#endif

}

struct Dx12Scene::Work {
    std::shared_ptr<const Programs> programs;
    ComPtr<ID3D12DescriptorHeap> srvs, samplers;
    std::vector<GpuDraw> draws;
    unsigned descriptor_capacity{};
    using TextureKey = std::pair<std::shared_ptr<const RenderAsset>, unsigned>;
    std::map<TextureKey, TextureUpload> textures;
    std::shared_ptr<const IblUpload> ibl;
    bool upload_ibl{};
    std::size_t mesh_draw_count{};
    std::array<float, 4> resolve_settings{};
};

struct Dx12Scene::State {
    explicit State(ID3D12Device* device) : device(device) {}
    double shader_compile_ms{};

    ID3D12Device* device;
    std::optional<Targets> targets;
    std::shared_ptr<const Programs> programs;
    std::shared_ptr<const IblUpload> cached_ibl;
    GeometryCache geometry;
    std::array<CachedStyle, 2> styles;
    std::map<std::string, std::shared_ptr<const RenderAsset>> builtins;
    std::uint64_t generation{};

    static void record_upload(const TextureUpload& upload, ID3D12GraphicsCommandList* commands)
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

    void record_uploads(const Work& work, ID3D12GraphicsCommandList* commands)
    {
        for (const auto& [key, upload] : work.textures) {
            if (upload.staging) record_upload(upload, commands);
        }
        if (work.upload_ibl) {
            for (const auto& upload : work.ibl->maps) record_upload(upload, commands);
            cached_ibl = work.ibl;
        }
    }

    void record_skin(const Work& work, ID3D12GraphicsCommandList* commands)
    {
        commands->SetComputeRootSignature(work.programs->skin_root.Get());
        commands->SetPipelineState(work.programs->skin.Get());
        for (const auto& draw : work.draws) {
            if (!draw.skinned) continue;
            commands->SetComputeRootShaderResourceView(0, draw.vertices->GetGPUVirtualAddress());
            commands->SetComputeRootShaderResourceView(1, draw.palette->GetGPUVirtualAddress());
            commands->SetComputeRootUnorderedAccessView(2, draw.skinned->GetGPUVirtualAddress());
            commands->SetComputeRoot32BitConstant(3, draw.vertex_count, 0);
            commands->Dispatch((draw.vertex_count + skin_group - 1) / skin_group, 1, 1);
        }
    }

    void record_geometry(const Work& work, ID3D12GraphicsCommandList* commands, bool shadow)
    {
        const auto depth = cpu_descriptor(device, targets->dsvs.Get(), shadow ? 1 : 0);
        viewport(commands, shadow ? shadow_size : targets->width, shadow ? shadow_size : targets->height);
        if (shadow) {
            commands->OMSetRenderTargets(0, nullptr, FALSE, &depth);
        } else {
            const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[]{cpu_descriptor(device, targets->rtvs.Get(), 0),
                cpu_descriptor(device, targets->rtvs.Get(), 1), cpu_descriptor(device, targets->rtvs.Get(), 2)};
            commands->OMSetRenderTargets(work.programs->requires_toon ? 3 : 2, rtvs, FALSE, &depth);
            commands->ClearRenderTargetView(rtvs[0], scene_background, 0, nullptr);
            commands->ClearRenderTargetView(rtvs[1], clear_normal, 0, nullptr);
            constexpr float empty_mask[4]{};
            commands->ClearRenderTargetView(rtvs[2], empty_mask, 0, nullptr);
        }
        commands->ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        commands->SetGraphicsRootSignature(work.programs->material_root.Get());
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        for (unsigned i = 0; i < work.draws.size(); ++i) {
            const auto& draw = work.draws[i];
            if (shadow ? !draw.cast_shadows : !draw.visible) continue;
            auto* source = draw.skinned ? draw.skinned.Get() : draw.vertices.Get();
            const D3D12_VERTEX_BUFFER_VIEW vertices{source->GetGPUVirtualAddress(),
                draw.vertex_count * static_cast<UINT>(sizeof(RenderVertex)), sizeof(RenderVertex)};
            const D3D12_INDEX_BUFFER_VIEW indices{draw.indices->GetGPUVirtualAddress(),
                draw.index_count * static_cast<UINT>(sizeof(std::uint32_t)), DXGI_FORMAT_R32_UINT};
            commands->SetPipelineState((shadow ? work.programs->shadow : work.programs->geometry)[draw.rasterizer].Get());
            commands->SetGraphicsRootConstantBufferView(0, draw.constants->GetGPUVirtualAddress());
            commands->SetGraphicsRootDescriptorTable(1, gpu_descriptor(device, work.srvs.Get(), i * srv_per_draw));
            commands->SetGraphicsRootDescriptorTable(2, gpu_descriptor(device, work.samplers.Get(), i * samplers_per_draw));
            commands->IASetVertexBuffers(0, 1, &vertices);
            commands->IASetIndexBuffer(&indices);
            commands->DrawIndexedInstanced(draw.index_count, 1, 0, 0, 0);
        }
    }

    void record_resolve(const Work& work, ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE sdr_view)
    {
        viewport(commands, targets->width, targets->height);
        commands->OMSetRenderTargets(1, &sdr_view, FALSE, nullptr);
        commands->SetGraphicsRootSignature(work.programs->resolve_root.Get());
        commands->SetPipelineState(work.programs->resolve.Get());
        commands->SetGraphicsRootDescriptorTable(0, gpu_descriptor(device, work.srvs.Get(),
            static_cast<unsigned>(work.draws.size()) * srv_per_draw));
        commands->SetGraphicsRoot32BitConstants(1, 4, work.resolve_settings.data(), 0);
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->DrawInstanced(3, 1, 0, 0);
    }

    void barriers(const Work& work, ID3D12GraphicsCommandList* commands, std::span<const GraphTransition> barriers,
                  ID3D12Resource* sdr, ID3D12Resource* swap_buffer)
    {
        for (const auto& barrier : barriers) {
            auto before = native_state(barrier.before);
            auto after = native_state(barrier.after);
            if (barrier.resource == "skinned") {
                for (const auto& draw : work.draws) {
                    if (draw.skinned) transition(commands, draw.skinned.Get(), before, after);
                }
                continue;
            }
            const std::map<std::string_view, ID3D12Resource*> resources{{"hdr", targets->hdr.Get()},
                {"normal", targets->normal.Get()}, {"depth", targets->depth.Get()}, {"shadow", targets->shadow.Get()},
                {"mask", targets->mask.Get()}, {"sdr", sdr}, {"swap", swap_buffer}};
            transition(commands, resources.at(barrier.resource), before, after);
        }
    }
};

Dx12Scene::Dx12Scene(ID3D12Device* device) : state_(std::make_unique<State>(device)) {}
Dx12Scene::~Dx12Scene() = default;

void Dx12Scene::resize(unsigned width, unsigned height)
{
    if (!state_->targets || state_->targets->width != width || state_->targets->height != height) {
        state_->targets = create_targets(state_->device, width, height);
    }
}

void Dx12Scene::install(const RenderGraph& graph, std::string_view shader, SceneStyleShaders style)
{
    if (shader.empty()) {
        // Retain the two most recent styles on this device for profile switches and undo.
        auto& [current, previous] = state_->styles;
        if (!current.matches(graph, style)) {
            if (!previous.matches(graph, style)) {
                auto candidate = create_programs(state_->device, graph, shader, style, state_->shader_compile_ms);
                previous = {graph, std::string(style.material), std::string(style.resolve), std::move(candidate)};
            }
            std::swap(current, previous);
        }
        state_->programs = current.programs;
    } else {
        state_->programs = create_programs(state_->device, graph, shader, style, state_->shader_compile_ms);
    }
    ++state_->generation;
}

std::uint64_t Dx12Scene::pipeline_generation() const noexcept { return state_->generation; }
double Dx12Scene::shader_compile_ms() const noexcept { return state_->shader_compile_ms; }

std::shared_ptr<Dx12Scene::Work> Dx12Scene::prepare(const RenderSnapshot& snapshot, std::shared_ptr<Work> work)
{
    if (snapshot.mesh_draws.size() + snapshot.draws.size() > max_draws) {
        fail("E_RENDER_DESCRIPTORS", "Scene draw bindings exceed frame descriptor capacity");
    }
    if (!state_->programs) install(scene_render_graph(), {});
    if (!work) work = std::make_shared<Work>();
    auto previous_textures = std::exchange(work->textures, {});
    work->upload_ibl = false;
    work->ibl.reset();
    work->programs = state_->programs;
    work->mesh_draw_count = snapshot.mesh_draws.size();
    auto draws = snapshot.mesh_draws;
    for (const auto& primitive : snapshot.draws) {
        auto it = state_->builtins.find(primitive.mesh);
        if (it == state_->builtins.end()) {
            it = state_->builtins.emplace(primitive.mesh, primitive_asset(primitive.mesh)).first;
        }
        draws.push_back({it->second, 0, primitive.world, {}, primitive.color});
    }

    const auto count = static_cast<unsigned>(draws.size());
    auto* device = state_->device;
    const auto& lighting = snapshot.lighting;
    const auto length = std::hypot(lighting.light_direction.x, lighting.light_direction.y, lighting.light_direction.z);
    const auto& eye = lighting.eye_m;
    const std::array camera{static_cast<float>(eye.x), static_cast<float>(eye.y), static_cast<float>(eye.z), lighting.exposure_ev};
    if (!finite(camera) || !std::isfinite(length) || length < 1e-9 || !std::isfinite(lighting.light_lux)
        || lighting.light_lux < 0 || lighting.light_lux > 1e9F || std::abs(lighting.exposure_ev) > 24
        || !unit_range(std::array{lighting.toon_ambient, lighting.toon_shadow_strength, lighting.toon_softness, lighting.toon_face_fill})
        || !unit_range(lighting.outline_color)) {
        fail("E_RENDER_LIGHTING", "Camera, light, exposure or outline color is outside the scene range");
    }
    const kernel::Vec3 light_direction{lighting.light_direction.x / length, lighting.light_direction.y / length,
        lighting.light_direction.z / length};
    const std::array light_parameters{static_cast<float>(light_direction.x), static_cast<float>(light_direction.y),
        static_cast<float>(light_direction.z), lighting.light_lux};
    work->resolve_settings = {lighting.exposure_ev, lighting.outline_color[0], lighting.outline_color[1], lighting.outline_color[2]};
    if (work->programs->requires_ibl && !lighting.ibl) fail("E_RENDER_IBL", "The selected style requires prepared environment lighting");
    if (lighting.ibl) {
        if (state_->cached_ibl && state_->cached_ibl->source == lighting.ibl) {
            work->ibl = state_->cached_ibl;
        } else {
            const auto& ibl = *lighting.ibl;
            if (!valid_ibl(ibl)) fail("E_RENDER_IBL", "Invalid environment cube or BRDF lookup layout");
            auto upload = std::make_shared<IblUpload>();
            upload->source = lighting.ibl;
            upload->maps[0] = upload_cube(device, ibl.irradiance);
            upload->maps[1] = upload_cube(device, ibl.prefiltered);
            const auto brdf_desc = texture(ibl.brdf_width, ibl.brdf_height, DXGI_FORMAT_R32G32_FLOAT, D3D12_RESOURCE_FLAG_NONE);
            const std::array planes{std::as_bytes(std::span{ibl.brdf_rg})};
            upload->maps[2] = upload_texture(device, brdf_desc, planes, sizeof(std::array<float, 2>));
            work->ibl = std::move(upload);
            work->upload_ibl = true;
        }
    }
    work->draws.resize(count);
    if (count > work->descriptor_capacity) {
        work->srvs = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            count * srv_per_draw + resolve_srv_count, true);
        work->samplers = descriptor_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, count * samplers_per_draw, true);
        work->descriptor_capacity = count;
    }
    const auto resolve_index = count * srv_per_draw;
    create_srv(device, state_->targets->hdr.Get(), linear_color, cpu_descriptor(device, work->srvs.Get(), resolve_index));
    create_srv(device, state_->targets->normal.Get(), linear_color, cpu_descriptor(device, work->srvs.Get(), resolve_index + 1));
    create_srv(device, state_->targets->depth.Get(), DXGI_FORMAT_R32_FLOAT, cpu_descriptor(device, work->srvs.Get(), resolve_index + 2));
    create_srv(device, state_->targets->mask.Get(), mask_format, cpu_descriptor(device, work->srvs.Get(), resolve_index + 3));

    auto light_projection = kernel::Mat4::identity();
    light_projection.rows[0][0] = light_projection.rows[1][1] = 1.0 / 18.0;
    light_projection.rows[2][2] = 1.0 / 80.0;
    const auto [lx, ly, lz] = light_direction;
    const auto up = std::abs(lz) > 0.98 ? kernel::Vec3{0, 1, 0} : kernel::Vec3{0, 0, 1};
    constexpr auto light_distance = 22.360679774997898;
    const auto light_view = kernel::look_to_lh({lx * light_distance, ly * light_distance, lz * light_distance},
        {-lx, -ly, -lz}, up);
    const auto light = *light_view * light_projection;
    std::map<std::array<std::uint8_t, 16>, unsigned> entity_masks;
    GeometryCache frame_geometry;
    unsigned next_mask = 1;

    for (unsigned i = 0; i < count; ++i) {
        const auto& draw = draws[i];
        if (!draw.asset || draw.asset->content_id.empty() || draw.primitive >= draw.asset->primitives.size()
            || !finite(draw.tint)) fail("E_RENDER_MESH", "Scene draw has no valid immutable primitive and tint");
        const auto& asset = *draw.asset;
        const auto& primitive = asset.primitives[draw.primitive];
        if (primitive.material >= asset.materials.size()) fail("E_RENDER_MATERIAL", "Primitive material index is out of range", asset.content_id);
        const auto& material = asset.materials[primitive.material];
        // Only immutable inputs are shared. Every instance still supplies its own current pose.
        auto [geometry_entry, first_instance] = frame_geometry.try_emplace(GeometryKey{draw.asset, draw.primitive});
        auto& geometry = geometry_entry->second;
        if (first_instance) {
            const auto cached = state_->geometry.find(geometry_entry->first);
            if (cached != state_->geometry.end()) geometry = cached->second;
            else geometry.highest_joint = validate_geometry(asset, primitive);
        }
        if (primitive.skinned && (!draw.pose || draw.pose->tick != snapshot.tick
            || geometry.highest_joint >= draw.pose->joint_palette.size() || draw.pose->joint_palette.size() > 128)) {
            fail("E_RENDER_PALETTE", "A skinned draw requires a bounded current palette covering all joints", asset.content_id);
        }
        validate_material(asset, material);
        if (work->programs->requires_toon && (draw.viewmodel || !material.toon)) {
            fail("E_RENDER_TOON_MATERIAL", "Toon requires a world-space opaque or mask draw and a prepared Toon variant", asset.content_id);
        }
        const auto inverse = kernel::inverse(draw.world);
        if (!inverse) fail("E_DX12_SNAPSHOT", "Scene world matrix must be invertible", asset.content_id);
        kernel::Mat4 normal = kernel::Mat4::identity();
        for (unsigned row = 0; row < 3; ++row) {
            for (unsigned col = 0; col < 3; ++col) normal.rows[row][col] = inverse->rows[col][row];
        }
        const auto& a = draw.world.rows[0];
        const auto& b = draw.world.rows[1];
        const auto& c = draw.world.rows[2];
        const auto determinant = a[0] * (b[1] * c[2] - b[2] * c[1])
            - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
        const bool mirrored = determinant < 0;
        DrawConstants constants{
            float_matrix(draw.world * snapshot.view_projection, "E_DX12_SNAPSHOT"),
            float_matrix(draw.world * light, "E_DX12_SNAPSHOT"), float_matrix(normal, "E_DX12_SNAPSHOT"),
            float_matrix(draw.world, "E_DX12_SNAPSHOT"), material.base_color, draw.tint,
            {material.emissive[0], material.emissive[1], material.emissive[2], material.alpha_cutoff},
            {material.metallic, material.roughness, material.normal_scale, mirrored ? -1.0F : 1.0F}, {},
            {0, material.alpha_mask, material.receive_shadows, 0}, {material.occlusion_strength, 0, 0, 0},
            camera, light_parameters,
        };
        if (work->programs->requires_toon) {
            const auto& toon = *material.toon;
            if (!valid_toon_material(toon)) {
                fail("E_RENDER_TOON_MATERIAL", "Invalid Toon bands, shadow color or outline width", asset.content_id);
            }
            for (std::size_t threshold = 0; threshold < toon.thresholds.size(); ++threshold) {
                const auto value = toon.thresholds[threshold];
                (threshold < 4 ? constants.toon_thresholds0 : constants.toon_thresholds1)[threshold % 4] = value;
            }
            unsigned mask = 0xffff;
            if (draw.world_outline) {
                if (draw.entity) {
                    auto [entry, inserted] = entity_masks.try_emplace(draw.entity->bytes, next_mask);
                    if (inserted) ++next_mask;
                    mask = entry->second;
                } else {
                    mask = next_mask++;
                }
            }
            constants.auxiliary = {material.occlusion_strength, lighting.toon_ambient, lighting.toon_shadow_strength, lighting.toon_softness};
            float head = 0;
            if (draw.cooked_node && *draw.cooked_node < asset.node_head_masks.size()) {
                const auto& region = asset.node_head_masks[*draw.cooked_node];
                if (region.whole_mesh) head = -1;
                else if (region.joint && primitive.skinned) head = static_cast<float>(*region.joint) + 1;
            }
            constants.toon_shadow = {toon.shadow_color_linear[0], toon.shadow_color_linear[1], toon.shadow_color_linear[2], lighting.toon_face_fill};
            constants.object_and_style = {static_cast<float>(mask), toon.outline_width_px,
                static_cast<float>(toon.thresholds.size()), head};
        }
        const auto maps = bindings(material);
        for (unsigned slot = 0; slot < maps.size(); ++slot) {
            ID3D12Resource* gpu_texture{};
            auto format = output_color;
            if (maps[slot]) {
                const auto binding = *maps[slot];
                // Immutable asset identity changes on reimport, even if the content label is retained.
                auto [entry, inserted] = work->textures.try_emplace(Work::TextureKey{draw.asset, binding.texture});
                if (inserted) {
                    const auto found = previous_textures.find(entry->first);
                    if (found == previous_textures.end()) {
                        entry->second = upload_texture(device, asset.textures[binding.texture]);
                    } else {
                        entry->second.resource = std::move(found->second.resource);
                    }
                }
                gpu_texture = entry->second.resource.Get();
                format = gpu_texture->GetDesc().Format;
                constants.material_flags[0] |= 1u << slot;
                if (slot < constants.uv_sets.size()) constants.uv_sets[slot] = binding.uv_set;
                else constants.material_flags[3] = binding.uv_set;
            }
            create_srv(device, gpu_texture, format, cpu_descriptor(device, work->srvs.Get(), i * srv_per_draw + slot));
            const auto desc = sampler(maps[slot].value_or(RenderTextureBinding{}));
            device->CreateSampler(&desc, cpu_descriptor(device, work->samplers.Get(), i * samplers_per_draw + slot));
        }
        create_srv(device, state_->targets->shadow.Get(), DXGI_FORMAT_R32_FLOAT,
            cpu_descriptor(device, work->srvs.Get(), i * srv_per_draw + 5));
        for (unsigned slot = 0; slot < 3; ++slot) {
            const bool cube = slot < 2;
            const auto format = cube ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32_FLOAT;
            create_srv(device, work->ibl ? work->ibl->maps[slot].resource.Get() : nullptr, format,
                cpu_descriptor(device, work->srvs.Get(), i * srv_per_draw + slot + 6), cube);
        }
        auto ibl_sampling = sampler(RenderTextureBinding{.wrap_s = 33071, .wrap_t = 33071});
        ibl_sampling.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        device->CreateSampler(&ibl_sampling, cpu_descriptor(device, work->samplers.Get(), i * samplers_per_draw + 5));

        auto& result = work->draws[i];
        result.vertex_count = static_cast<unsigned>(primitive.vertices.size());
        result.index_count = static_cast<unsigned>(primitive.indices.size());
        result.rasterizer = material.double_sided ? 0 : mirrored ? 2 : 1;
        result.visible = draw.visible;
        result.cast_shadows = draw.casts_shadow && material.cast_shadows;
        if (!geometry.vertices) {
            upload_bytes(device, geometry.vertices, std::as_bytes(std::span{primitive.vertices}));
            upload_bytes(device, geometry.indices, std::as_bytes(std::span{primitive.indices}));
        }
        result.vertices = geometry.vertices;
        result.indices = geometry.indices;
        upload_bytes(device, result.constants, std::as_bytes(std::span{&constants, 1}));
        if (primitive.skinned) {
            std::vector<std::array<float, 16>> palette;
            palette.reserve(draw.pose->joint_palette.size());
            for (const auto& joint : draw.pose->joint_palette) {
                if (joint.rows[0][3] != 0 || joint.rows[1][3] != 0 || joint.rows[2][3] != 0 || joint.rows[3][3] != 1) {
                    fail("E_RENDER_PALETTE", "Joint palette must contain affine transforms", asset.content_id);
                }
                palette.push_back(float_matrix(joint, "E_RENDER_PALETTE"));
            }
            upload_bytes(device, result.palette, std::as_bytes(std::span{palette}));
            const auto bytes = primitive.vertices.size() * sizeof(RenderVertex);
            if (!result.skinned || result.skinned->GetDesc().Width < bytes) {
                result.skinned = create_resource(device, buffer(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
        } else {
            result.skinned.Reset();
            result.palette.Reset();
        }
    }
    // Bound the lookup to one frame. In-flight draws retain their own resource references.
    state_->geometry = std::move(frame_geometry);
    return work;
}

void Dx12Scene::record(const Work& work, ID3D12GraphicsCommandList* commands, ID3D12Resource* sdr,
                       D3D12_CPU_DESCRIPTOR_HANDLE sdr_view, ID3D12Resource* swap_buffer,
                       [[maybe_unused]] const contracts::RenderDebugOverlay* overlay)
{
    ID3D12DescriptorHeap* heaps[]{work.srvs.Get(), work.samplers.Get()};
    commands->SetDescriptorHeaps(2, heaps);
    for (const auto& pass : work.programs->graph.passes) {
        state_->barriers(work, commands, pass.transitions, sdr, swap_buffer);
        if (pass.name == "upload") state_->record_uploads(work, commands);
        else if (pass.name == "skin") state_->record_skin(work, commands);
        else if (pass.name == "shadow") state_->record_geometry(work, commands, true);
        else if (pass.name == "geometry") state_->record_geometry(work, commands, false);
        else if (pass.name == "resolve") {
            state_->record_resolve(work, commands, sdr_view);
#ifdef MAHA_DEVELOPMENT_OVERLAY
            if (overlay) record_debug_overlay(commands, sdr_view, state_->targets->width, state_->targets->height, *overlay);
#endif
        }
        else if (pass.name == "present") commands->CopyResource(swap_buffer, sdr);
    }
    state_->barriers(work, commands, work.programs->graph.final_transitions, sdr, swap_buffer);
}

Dx12Scene::SkinBuffer Dx12Scene::skin_buffer(const Work& work, std::size_t mesh_draw)
{
    if (mesh_draw >= work.mesh_draw_count || !work.draws[mesh_draw].skinned) {
        fail("E_SKIN_READBACK_DRAW", "The rendered mesh draw has no GPU-skinned buffer");
    }
    const auto& draw = work.draws[mesh_draw];
    return {draw.skinned.Get(), draw.vertex_count};
}

}
