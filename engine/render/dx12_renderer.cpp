#include "engine/render/dx12_renderer.hpp"
#include "engine/render/dx12_compositor.hpp"
#include "engine/contracts/primitive_mesh.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include "engine/render/dx12_scene.hpp"
#include "engine/render/dx12_vfx.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace maha::render {
namespace {

using Microsoft::WRL::ComPtr;
using kernel::Diagnostic;
using kernel::Result;
using View = contracts::PrimitiveMeshView;

constexpr unsigned frame_count = 2;
constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;
constexpr float background[4]{0.07F, 0.10F, 0.16F, 1.0F};

constexpr std::string_view default_shader = R"(
cbuffer DrawParameters : register(b0) {
    row_major float4x4 world_view_projection;
    float4 object_color;
};
float4 vertex_main(float3 p : POSITION) : SV_Position {
    return mul(float4(p, 1), world_view_projection);
}
float4 pixel_main() : SV_Target {
    return object_color;
}
)";

using Failure = Dx12Failure;

[[noreturn]] void fail(std::string code, std::string message)
{
    throw Failure{{std::move(code), std::move(message), {}}};
}

std::string hresult_text(HRESULT value)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    auto digits = static_cast<std::uint32_t>(value);
    std::string result{"0x00000000"};
    for (std::size_t i = result.size(); i > 2; --i) {
        result[i - 1] = hex[digits & 15];
        digits >>= 4;
    }
    return result;
}

void check(HRESULT result, std::string_view operation, ID3D12Device* device = nullptr, const char* code = "E_DX12")
{
    if (SUCCEEDED(result)) return;
    const HRESULT removal = device ? device->GetDeviceRemovedReason() : S_OK;
    const bool device_removed = FAILED(removal) || result == DXGI_ERROR_DEVICE_REMOVED
        || result == DXGI_ERROR_DEVICE_RESET || result == DXGI_ERROR_DEVICE_HUNG;
    auto message = std::string(operation) + " failed (" + hresult_text(result) + ")";
    if (device_removed) {
        message += "; removal reason " + hresult_text(FAILED(removal) ? removal : result);
    }
    fail(device_removed ? "E_DX12_DEVICE_REMOVED" : code, std::move(message));
}

std::string to_utf8(const wchar_t* value)
{
    const auto length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) return {};
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, result.data(), length, nullptr, nullptr);
    result.pop_back();
    return result;
}

std::optional<std::string> driver_version(IDXGIAdapter& adapter)
{
    LARGE_INTEGER version{};
    if (FAILED(adapter.CheckInterfaceSupport(__uuidof(IDXGIDevice), &version)) || version.QuadPart == 0) return {};
    const auto bits = static_cast<std::uint64_t>(version.QuadPart);
    std::string text;
    for (const auto shift : {48, 32, 16, 0}) {
        if (!text.empty()) text.push_back('.');
        text += std::to_string((bits >> shift) & 0xFFFF);
    }
    return text;
}

void validate_extent(unsigned width, unsigned height)
{
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
        fail("E_DX12_EXTENT", "width and height must describe a supported nonempty 2D texture");
    }
}

D3D12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = type;
    properties.CreationNodeMask = 1;
    properties.VisibleNodeMask = 1;
    return properties;
}

D3D12_RESOURCE_DESC buffer_description(UINT64 size)
{
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN,
            {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
}

D3D12_RESOURCE_DESC texture_description(unsigned width, unsigned height, DXGI_FORMAT format,
                                        D3D12_RESOURCE_FLAGS flags)
{
    return {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, width, height, 1, 1, format, {1, 0},
            D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return barrier;
}

ComPtr<ID3DBlob> compile(std::string_view shader, const char* entry, const char* profile, double& compile_ms)
{
    ComPtr<ID3DBlob> bytecode, errors;
    const auto start = std::chrono::steady_clock::now();
    const auto result = D3DCompile(shader.data(), shader.size(), "maha-primitives.hlsl", nullptr,
                                   nullptr, entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0,
                                   &bytecode, &errors);
    compile_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (FAILED(result)) {
        const auto details = errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                                  errors->GetBufferSize()) : hresult_text(result);
        fail("E_DX12_SHADER", std::string(entry) + ": " + details);
    }
    return bytecode;
}

struct Mesh {
    ComPtr<ID3D12Resource> vertices;
    ComPtr<ID3D12Resource> indices;
    D3D12_VERTEX_BUFFER_VIEW vertex_view{};
    D3D12_INDEX_BUFFER_VIEW index_view{};
    unsigned index_count{};
};

struct Draw {
    const Mesh* mesh{};
    std::array<float, 20> constants{};
};

struct MappedReadback {
    ID3D12Resource* resource;
    const std::byte* data{};

    ~MappedReadback()
    {
        if (data) {
            const D3D12_RANGE untouched{0, 0};
            resource->Unmap(0, &untouched);
        }
    }
};

auto bmp_headers(unsigned width, unsigned height)
{
    BITMAPFILEHEADER file_header{};
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = static_cast<LONG>(width);
    info.biHeight = -static_cast<LONG>(height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = width * height * 4;
    file_header.bfType = 0x4D42;
    file_header.bfOffBits = sizeof(file_header) + sizeof(info);
    file_header.bfSize = file_header.bfOffBits + info.biSizeImage;
    return std::pair{file_header, info};
}

void write_bmp(const std::filesystem::path& path, const std::byte* data, std::size_t pitch,
               unsigned width, unsigned height)
{
    const auto [file_header, info] = bmp_headers(width, height);
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) fail("E_DX12_CAPTURE", "could not open BMP destination");
    output.write(reinterpret_cast<const char*>(&file_header), sizeof(file_header));
    output.write(reinterpret_cast<const char*>(&info), sizeof(info));
    std::vector<char> row(static_cast<std::size_t>(width) * 4);
    for (unsigned y = 0; y < height; ++y) {
        std::memcpy(row.data(), data + pitch * y, row.size());
        for (std::size_t i = 0; i < row.size(); i += 4) std::swap(row[i], row[i + 2]);
        output.write(row.data(), static_cast<std::streamsize>(row.size()));
    }
    output.close();
    if (!output) fail("E_DX12_CAPTURE", "could not write BMP destination");
}

template<typename Fn>
Result<void> attempt(std::optional<Diagnostic>& stopped, Fn action)
{
    if (stopped) return std::unexpected(*stopped);
    try {
        action();
        return {};
    } catch (const Failure& failure) {
        const auto& code = failure.info.code;
        if (code == "E_DX12" || code == "E_DX12_DEVICE_REMOVED" || code == "E_DX12_FENCE") {
            stopped = failure.info;
        }
        return std::unexpected(failure.info);
    } catch (const std::exception& failure) {
        stopped = Diagnostic{"E_DX12", failure.what(), {}};
        return std::unexpected(*stopped);
    }
}

}

struct Dx12Renderer::State {
    struct Frame {
        ComPtr<ID3D12Resource> back_buffer;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
        UINT64 fence{};
        std::shared_ptr<Dx12Scene::Work> scene_resources;
        std::shared_ptr<Dx12Vfx::Work> vfx;
        std::uint64_t measured_submission{};
    };
    struct Timing {
        ComPtr<ID3D12QueryHeap> queries;
        ComPtr<ID3D12Resource> readback;
        UINT64 frequency{};
        Dx12Measurement data;
    };
    struct PublishedScene {
        Frame* frame;
        std::uint64_t tick;
    };
    struct SkinTransfer {
        Frame frame;
        ComPtr<ID3D12Resource> output;
    };

    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIAdapter3> memory_adapter;
    ComPtr<IDXGISwapChain3> swap_chain;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> views;
    ComPtr<ID3D12DescriptorHeap> depth_view;
    ComPtr<ID3D12Resource> color;
    ComPtr<ID3D12Resource> depth;
    ComPtr<ID3D12RootSignature> signature;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12InfoQueue> info_queue;
    std::array<Frame, frame_count> frames;
    std::array<Mesh, 2> meshes;
    std::unique_ptr<Dx12Scene> scene;
    Dx12Vfx effects;
    bool styled_scene{};
    std::optional<PublishedScene> published_scene;
    // Retire a slot only after its fence. A rejected candidate must leave the published skin readable.
    std::shared_ptr<Dx12Scene::Work> recycled_scene;
    std::optional<SkinTransfer> pending_skin_transfer;
    std::optional<Timing> timing;
    std::optional<std::string> driver;
    double shader_compile_ms{};
    HANDLE event{};
    UINT64 fence_number{};
    unsigned width{};
    unsigned height{};
    DWORD owner_thread{GetCurrentThreadId()};
    bool has_image{};
    Dx12Stats metrics;
    std::optional<Diagnostic> stopped;

    ~State()
    {
        if (!event) return;
        try {
            if (queue && fence) flush();
        } catch (...) {
        }
        CloseHandle(event);
    }

    void check_thread() const
    {
        if (GetCurrentThreadId() != owner_thread) fail("E_DX12_THREAD", "renderer used outside its owner thread");
    }

    void select_adapter(IDXGIFactory6& factory, bool software_dx12)
    {
        ComPtr<IDXGIAdapter1> selected;
        DXGI_ADAPTER_DESC1 descriptor{};
        if (software_dx12) {
            check(factory.EnumWarpAdapter(IID_PPV_ARGS(&selected)), "enumerate WARP adapter", nullptr, "E_DX12_GPU");
            check(selected->GetDesc1(&descriptor), "inspect WARP adapter", nullptr, "E_DX12_GPU");
            if ((descriptor.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) fail("E_DX12_GPU", "WARP adapter is not reported as software");
            check(D3D12CreateDevice(selected.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)),
                  "create WARP device", nullptr, "E_DX12_GPU");
        } else {
            for (UINT index = 0; ; ++index) {
                ComPtr<IDXGIAdapter1> adapter;
                const auto result = factory.EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                                       IID_PPV_ARGS(&adapter));
                if (result == DXGI_ERROR_NOT_FOUND) break;
                check(result, "enumerate adapters");
                check(adapter->GetDesc1(&descriptor), "inspect adapter");
                if (descriptor.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
                if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
                    selected = std::move(adapter);
                    break;
                }
            }
            if (!device) fail("E_DX12_GPU", "no hardware D3D12 adapter was available");
        }
        metrics.adapter = to_utf8(descriptor.Description);
        metrics.software_adapter = (descriptor.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
        driver = driver_version(*selected.Get());
        static_cast<void>(selected.As(&memory_adapter));
    }

    void initialize(HWND hwnd, unsigned w, unsigned h, bool debug, std::string_view shader, bool software_dx12)
    {
        validate_extent(w, h);
        if (!hwnd || GetWindowThreadProcessId(hwnd, nullptr) != owner_thread) {
            fail("E_DX12_WINDOW", "renderer requires a Win32 window owned by its thread");
        }
        if (debug) {
            ComPtr<ID3D12Debug> layer;
            if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)))) {
                fail("E_DX12_DEBUG_UNAVAILABLE", "D3D12 debug layer could not be enabled");
            }
            layer->EnableDebugLayer();
            ComPtr<ID3D12Debug1> gpu_layer;
            if (SUCCEEDED(layer.As(&gpu_layer))) gpu_layer->SetEnableGPUBasedValidation(TRUE);
        }

        ComPtr<IDXGIFactory6> factory;
        check(CreateDXGIFactory2(debug ? DXGI_CREATE_FACTORY_DEBUG : 0,
                                 IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
        select_adapter(*factory.Get(), software_dx12);
        if (debug) {
            check(device.As(&info_queue), "open D3D12 info queue", device.Get());
            metrics.debug_layer = true;
        }

        D3D12_COMMAND_QUEUE_DESC descriptor{};
        descriptor.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(device->CreateCommandQueue(&descriptor, IID_PPV_ARGS(&queue)), "create queue", device.Get());
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "create fence", device.Get());
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) fail("E_DX12_FENCE", "could not create the fence event");

        DXGI_SWAP_CHAIN_DESC1 swap{};
        swap.Width = w;
        swap.Height = h;
        swap.Format = color_format;
        swap.SampleDesc = {1, 0};
        swap.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap.BufferCount = frame_count;
        swap.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> created;
        check(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &swap, nullptr, nullptr, &created),
              "create swap chain", device.Get());
        check(factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER), "set window association", device.Get());
        check(created.As(&swap_chain), "open swap-chain interface", device.Get());

        D3D12_DESCRIPTOR_HEAP_DESC rtv{};
        rtv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtv.NumDescriptors = 1;
        check(device->CreateDescriptorHeap(&rtv, IID_PPV_ARGS(&views)), "create RTV heap", device.Get());
        D3D12_DESCRIPTOR_HEAP_DESC dsv{};
        dsv.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        dsv.NumDescriptors = 1;
        check(device->CreateDescriptorHeap(&dsv, IID_PPV_ARGS(&depth_view)), "create DSV heap", device.Get());
        for (auto& frame : frames) {
            open_commands(frame);
            check(frame.commands->Close(), "close empty frame list", device.Get());
        }
        create_targets(w, h);
        create_pipeline(shader.empty() ? default_shader : shader);
        meshes[0] = create_mesh(*contracts::primitive_mesh("builtin.cube"));
        meshes[1] = create_mesh(*contracts::primitive_mesh("builtin.triangle"));
    }

    void open_commands(Frame& frame, const char* code = "E_DX12")
    {
        check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)),
              "create allocator", device.Get(), code);
        check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frame.allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&frame.commands)), "create command list", device.Get(), code);
    }

    ComPtr<ID3D12Resource> resource(D3D12_HEAP_TYPE type, const D3D12_RESOURCE_DESC& descriptor,
                                    D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear = nullptr,
                                    const char* code = "E_DX12")
    {
        auto properties = heap(type);
        ComPtr<ID3D12Resource> created;
        check(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &descriptor, state, clear,
                                               IID_PPV_ARGS(&created)), "create GPU resource", device.Get(), code);
        return created;
    }

    void create_targets(unsigned w, unsigned h)
    {
        for (unsigned index = 0; index < frame_count; ++index) {
            check(swap_chain->GetBuffer(index, IID_PPV_ARGS(&frames[index].back_buffer)),
                  "read swap-chain buffer", device.Get());
        }
        D3D12_CLEAR_VALUE clear_color{};
        clear_color.Format = color_format;
        std::memcpy(clear_color.Color, background, sizeof(background));
        color = resource(D3D12_HEAP_TYPE_DEFAULT,
                         texture_description(w, h, color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET),
                         D3D12_RESOURCE_STATE_RENDER_TARGET, &clear_color);
        device->CreateRenderTargetView(color.Get(), nullptr, views->GetCPUDescriptorHandleForHeapStart());

        D3D12_CLEAR_VALUE clear_depth{};
        clear_depth.Format = depth_format;
        clear_depth.DepthStencil.Depth = 1;
        depth = resource(D3D12_HEAP_TYPE_DEFAULT,
                         texture_description(w, h, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL),
                         D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear_depth);
        const D3D12_DEPTH_STENCIL_VIEW_DESC dsv{depth_format, D3D12_DSV_DIMENSION_TEXTURE2D};
        device->CreateDepthStencilView(depth.Get(), &dsv, depth_view->GetCPUDescriptorHandleForHeapStart());
        width = w;
        height = h;
        has_image = false;
    }

    void create_pipeline(std::string_view shader)
    {
        const auto vertex = compile(shader, "vertex_main", "vs_5_1", shader_compile_ms);
        const auto pixel = compile(shader, "pixel_main", "ps_5_1", shader_compile_ms);

        D3D12_ROOT_PARAMETER uniform{};
        uniform.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        uniform.Constants = {0, 0, 20};
        D3D12_ROOT_SIGNATURE_DESC root{};
        root.NumParameters = 1;
        root.pParameters = &uniform;
        root.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ComPtr<ID3DBlob> serialized, errors;
        check(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
              "serialize root signature", device.Get());
        check(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                          IID_PPV_ARGS(&signature)), "create root signature", device.Get());

        D3D12_INPUT_ELEMENT_DESC position{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                          D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
        state.pRootSignature = signature.Get();
        state.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        state.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        state.InputLayout = {&position, 1};
        state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        state.SampleMask = UINT_MAX;
        state.SampleDesc = {1, 0};
        state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        state.RasterizerState.DepthClipEnable = TRUE;
        auto& target = state.BlendState.RenderTarget[0];
        target.SrcBlend = target.SrcBlendAlpha = D3D12_BLEND_ONE;
        target.DestBlend = target.DestBlendAlpha = D3D12_BLEND_ZERO;
        target.BlendOp = target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        target.LogicOp = D3D12_LOGIC_OP_NOOP;
        target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        state.DepthStencilState.DepthEnable = TRUE;
        state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        state.DepthStencilState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
        state.DepthStencilState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
        state.DepthStencilState.FrontFace = state.DepthStencilState.BackFace =
            {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
        state.NumRenderTargets = 1;
        state.RTVFormats[0] = color_format;
        state.DSVFormat = depth_format;
        check(device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&pipeline)),
              "create graphics pipeline", device.Get());
    }

    ComPtr<ID3D12Resource> upload(std::span<const std::byte> bytes)
    {
        auto uploaded = resource(D3D12_HEAP_TYPE_UPLOAD, buffer_description(bytes.size()),
                                 D3D12_RESOURCE_STATE_GENERIC_READ);
        void* mapped{};
        const D3D12_RANGE unread{0, 0};
        check(uploaded->Map(0, &unread, &mapped), "map upload", device.Get());
        std::memcpy(mapped, bytes.data(), bytes.size());
        uploaded->Unmap(0, nullptr);
        return uploaded;
    }

    Mesh create_mesh(View view)
    {
        Mesh mesh;
        mesh.vertices = upload(std::as_bytes(view.vertices));
        mesh.indices = upload(std::as_bytes(view.indices));
        mesh.vertex_view = {mesh.vertices->GetGPUVirtualAddress(),
                            static_cast<UINT>(view.vertices.size_bytes()), sizeof(contracts::PrimitiveVertex)};
        mesh.index_view = {mesh.indices->GetGPUVirtualAddress(),
                           static_cast<UINT>(view.indices.size_bytes()), DXGI_FORMAT_R16_UINT};
        mesh.index_count = static_cast<unsigned>(view.indices.size());
        return mesh;
    }

    UINT64 signal()
    {
        if (fence_number == std::numeric_limits<UINT64>::max() - 1) {
            fail("E_DX12_FENCE", "fence counter exhausted");
        }
        const auto value = fence_number + 1;
        check(queue->Signal(fence.Get(), value), "signal fence", device.Get());
        ++metrics.signaled_fences;
        fence_number = value;
        return value;
    }

    UINT64 completed() const
    {
        const auto value = fence->GetCompletedValue();
        if (value == std::numeric_limits<UINT64>::max()) check(DXGI_ERROR_DEVICE_REMOVED, "read fence", device.Get());
        return value;
    }

    void wait(UINT64 value)
    {
        if (completed() >= value) return;
        check(fence->SetEventOnCompletion(value, event), "arm fence event", device.Get());
        const auto outcome = WaitForSingleObject(event, 10000);
        check(device->GetDeviceRemovedReason(), "wait for GPU", device.Get());
        if (outcome != WAIT_OBJECT_0 || completed() < value) {
            fail("E_DX12_FENCE", outcome == WAIT_TIMEOUT ? "GPU fence wait timed out" : "GPU fence did not complete");
        }
    }

    void flush() { wait(signal()); }

    void sample_memory()
    {
        if (!timing || !memory_adapter) return;
        DXGI_QUERY_VIDEO_MEMORY_INFO sample{};
        if (SUCCEEDED(memory_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &sample))) {
            timing->data.local_memory_available = true;
            timing->data.local_memory_peak_bytes = std::max(timing->data.local_memory_peak_bytes, sample.CurrentUsage);
        }
    }

    void begin_measurement()
    {
        check_thread();
        if (timing) fail("E_DX12_MEASUREMENT", "GPU measurement is already active");
        Timing candidate;
        check(queue->GetTimestampFrequency(&candidate.frequency), "read GPU timestamp frequency", device.Get(), "E_DX12_MEASUREMENT");
        if (!candidate.frequency) fail("E_DX12_MEASUREMENT", "GPU timestamp frequency is zero");
        const D3D12_QUERY_HEAP_DESC queries{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, frame_count * 2, 0};
        check(device->CreateQueryHeap(&queries, IID_PPV_ARGS(&candidate.queries)),
              "create GPU timestamp queries", device.Get(), "E_DX12_MEASUREMENT");
        candidate.readback = resource(D3D12_HEAP_TYPE_READBACK, buffer_description(queries.Count * sizeof(UINT64)),
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, "E_DX12_MEASUREMENT");
        timing.emplace(std::move(candidate));
        sample_memory();
    }

    unsigned first_query(const Frame& frame) const
    {
        return 2 * static_cast<unsigned>(&frame - frames.data());
    }

    void collect_timing(Frame& frame)
    {
        if (!timing || !frame.measured_submission) return;
        // Each readback slot is read only after its frame's submission fence has completed.
        std::array<UINT64, 2> ticks{};
        const auto offset = first_query(frame) * sizeof(UINT64);
        const D3D12_RANGE range{offset, offset + sizeof(ticks)};
        void* mapped{};
        const auto& readback = timing->readback;
        check(readback->Map(0, &range, &mapped), "map GPU timestamp results", device.Get(), "E_DX12_MEASUREMENT");
        const MappedReadback view{readback.Get(), static_cast<const std::byte*>(mapped)};
        std::memcpy(ticks.data(), view.data + offset, sizeof(ticks));
        if (ticks[1] < ticks[0]) fail("E_DX12_MEASUREMENT", "GPU timestamp pair is out of order");
        const auto elapsed_ms = static_cast<double>(ticks[1] - ticks[0]) * 1000.0 / timing->frequency;
        timing->data.frames.push_back({frame.measured_submission, elapsed_ms});
        frame.measured_submission = 0;
    }

    void record_start_timestamp(Frame& frame)
    {
        if (timing) frame.commands->EndQuery(timing->queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first_query(frame));
    }

    Dx12Measurement end_measurement()
    {
        check_thread();
        if (!timing) fail("E_DX12_MEASUREMENT", "GPU measurement is not active");
        flush();
        for (auto& frame : frames) collect_timing(frame);
        sample_memory();
        auto result = std::move(timing->data);
        timing.reset();
        std::ranges::sort(result.frames, {}, &Dx12GpuFrame::submitted_frame);
        result.shader_compile_ms = shader_compile_ms + (scene ? scene->shader_compile_ms() : 0.0);
        result.adapter = metrics.adapter;
        result.driver = driver;
        return result;
    }

    void resize(unsigned w, unsigned h)
    {
        check_thread();
        if (!w || !h) {
            metrics.suspended = true;
            has_image = false;
            published_scene.reset();
            return;
        }
        validate_extent(w, h);
        if (w != width || h != height) {
            flush();
            published_scene.reset();
            // Scene buffers are extent independent. prepare() rebinds the new target descriptors.
            for (auto& frame : frames) frame.back_buffer.Reset();
            color.Reset();
            depth.Reset();
            metrics.suspended = true;
            check(swap_chain->ResizeBuffers(frame_count, w, h, color_format, 0), "resize swap chain", device.Get());
            create_targets(w, h);
            ++metrics.resize_count;
        }
        metrics.suspended = false;
    }

    std::vector<Draw> prepare(const contracts::RenderSnapshot& snapshot) const
    {
        std::vector<Draw> prepared;
        prepared.reserve(snapshot.draws.size());
        for (const auto& item : snapshot.draws) {
            const auto* mesh = item.mesh == "builtin.cube" ? &meshes[0]
                             : item.mesh == "builtin.triangle" ? &meshes[1] : nullptr;
            if (!mesh) fail("E_DX12_MESH", "unsupported primitive: " + item.mesh);
            Draw draw{mesh};
            const auto matrix = item.world * snapshot.view_projection;
            for (std::size_t row = 0; row < 4; ++row) {
                for (std::size_t column = 0; column < 4; ++column) {
                    const auto value = matrix.rows[row][column];
                    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) {
                        fail("E_DX12_SNAPSHOT", "world-view-projection contains a nonfinite or out-of-range value");
                    }
                    draw.constants[row * 4 + column] = static_cast<float>(value);
                }
            }
            for (std::size_t i = 0; i < item.color.size(); ++i) {
                if (!std::isfinite(item.color[i])) fail("E_DX12_SNAPSHOT", "draw color is not finite");
                draw.constants[16 + i] = item.color[i];
            }
            prepared.push_back(draw);
        }
        return prepared;
    }

    void render(const contracts::RenderSnapshot& snapshot, bool vsync, Dx12Compositor* compositor)
    {
        check_thread();
        if (metrics.suspended) return;
        if (!snapshot.mesh_draws.empty() || (styled_scene && !snapshot.draws.empty())) {
            render_scene(snapshot, vsync, compositor);
            return;
        }
        const auto draws = prepare(snapshot);
        auto& frame = frames[swap_chain->GetCurrentBackBufferIndex()];
        wait(frame.fence);
        collect_timing(frame);
        effects.prepare(device.Get(), color_format, depth.Get(), snapshot, frame.vfx, shader_compile_ms);
        if (frame.fence) ++metrics.allocator_reuses;
        frame.scene_resources.reset();
        check(frame.allocator->Reset(), "reset frame allocator", device.Get());
        auto* commands = frame.commands.Get();
        check(commands->Reset(frame.allocator.Get(), pipeline.Get()), "reset frame list", device.Get());
        record_start_timestamp(frame);
        const auto rtv = views->GetCPUDescriptorHandleForHeapStart();
        const auto dsv = depth_view->GetCPUDescriptorHandleForHeapStart();
        const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        const D3D12_RECT clip{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        commands->RSSetViewports(1, &viewport);
        commands->RSSetScissorRects(1, &clip);
        commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        commands->ClearRenderTargetView(rtv, background, 0, nullptr);
        commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);
        commands->SetGraphicsRootSignature(signature.Get());
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        for (const auto& draw : draws) {
            commands->SetGraphicsRoot32BitConstants(0, static_cast<UINT>(draw.constants.size()), draw.constants.data(), 0);
            commands->IASetVertexBuffers(0, 1, &draw.mesh->vertex_view);
            commands->IASetIndexBuffer(&draw.mesh->index_view);
            commands->DrawIndexedInstanced(draw.mesh->index_count, 1, 0, 0, 0);
        }
        if (frame.vfx) effects.record(*frame.vfx, commands, rtv);

        // Flip-discard swap-chain buffers do not retain the frame for later capture.
        const D3D12_RESOURCE_BARRIER into_copy[]{
            transition(color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
            transition(frame.back_buffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        commands->ResourceBarrier(2, into_copy);
        commands->CopyResource(frame.back_buffer.Get(), color.Get());
        const D3D12_RESOURCE_BARRIER out_of_copy[]{
            transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
            transition(frame.back_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        };
        commands->ResourceBarrier(2, out_of_copy);
        submit(frame, vsync, compositor);
        published_scene.reset();
    }

    Dx12Scene& scene_backend()
    {
        if (!scene) scene = std::make_unique<Dx12Scene>(device.Get());
        return *scene;
    }

    void render_scene(const contracts::RenderSnapshot& snapshot, bool vsync, Dx12Compositor* compositor)
    {
        auto& backend = scene_backend();
        backend.resize(width, height);
        auto work = backend.prepare(snapshot, std::move(recycled_scene));
        auto& frame = frames[swap_chain->GetCurrentBackBufferIndex()];
        wait(frame.fence);
        collect_timing(frame);
        frame.vfx.reset();
        if (frame.fence) ++metrics.allocator_reuses;
        recycled_scene = std::exchange(frame.scene_resources, std::move(work));
        check(frame.allocator->Reset(), "reset scene allocator", device.Get());
        check(frame.commands->Reset(frame.allocator.Get(), nullptr), "reset scene command list", device.Get());
        record_start_timestamp(frame);
        backend.record(*frame.scene_resources, frame.commands.Get(), color.Get(),
            views->GetCPUDescriptorHandleForHeapStart(), frame.back_buffer.Get(), snapshot.overlay ? &*snapshot.overlay : nullptr);
        submit(frame, vsync, compositor);
        published_scene = PublishedScene{&frame, snapshot.tick};
        ++metrics.scene_frames;
        metrics.pipeline_generation = backend.pipeline_generation();
        for (const auto& draw : snapshot.mesh_draws) {
            const auto& primitive = draw.asset->primitives[draw.primitive];
            if (primitive.skinned) ++metrics.skinned_draws;
            if (draw.visible) ++metrics.visible_mesh_draws;
            if (draw.casts_shadow && draw.asset->materials[primitive.material].cast_shadows) ++metrics.shadow_mesh_draws;
        }
    }

    void submit(Frame& frame, bool vsync, Dx12Compositor* compositor)
    {
        if (compositor) {
            compositor->record(frame.commands.Get(), color.Get(), frame.back_buffer.Get(),
                               static_cast<unsigned>(&frame - frames.data()));
        }
        if (timing) {
            const auto first = first_query(frame);
            frame.commands->EndQuery(timing->queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first + 1);
            frame.commands->ResolveQueryData(timing->queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first, 2,
                timing->readback.Get(), first * sizeof(UINT64));
        }
        execute(frame.commands.Get());
        const auto presented = swap_chain->Present(vsync ? 1 : 0, 0);
        frame.fence = signal();
        check(presented, "Present", device.Get());
        ++metrics.submitted_frames;
        if (timing) {
            frame.measured_submission = metrics.submitted_frames;
            sample_memory();
        }
        has_image = true;
    }

    void execute(ID3D12GraphicsCommandList* commands)
    {
        check(commands->Close(), "close command list", device.Get());
        execute_closed(commands);
    }

    void execute_closed(ID3D12GraphicsCommandList* commands)
    {
        ID3D12CommandList* lists[]{commands};
        queue->ExecuteCommandLists(1, lists);
    }

    SkinReadback readback_skin(std::uint64_t expected_tick, std::size_t mesh_draw)
    {
        check_thread();
        if (!published_scene || published_scene->tick != expected_tick) {
            fail("E_SKIN_READBACK_FRAME", "Skin readback requires the latest submitted scene and its tick");
        }
        const auto& frame = *published_scene->frame;
        const auto source = Dx12Scene::skin_buffer(*frame.scene_resources, mesh_draw);
        const auto bytes = static_cast<UINT64>(source.vertex_count) * sizeof(contracts::RenderVertex);
        SkinTransfer transfer{{}, resource(D3D12_HEAP_TYPE_READBACK, buffer_description(bytes),
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, "E_SKIN_READBACK_GPU")};
        open_commands(transfer.frame, "E_SKIN_READBACK_GPU");
        auto* commands = transfer.frame.commands.Get();
        constexpr auto rendered = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        const auto into_copy = transition(source.resource, rendered, D3D12_RESOURCE_STATE_COPY_SOURCE);
        commands->ResourceBarrier(1, &into_copy);
        commands->CopyBufferRegion(transfer.output.Get(), 0, source.resource, 0, bytes);
        const auto restore = transition(source.resource, D3D12_RESOURCE_STATE_COPY_SOURCE, rendered);
        commands->ResourceBarrier(1, &restore);
        check(commands->Close(), "close skinned vertex readback list", device.Get(), "E_SKIN_READBACK_GPU");
        // Keep the copy resources alive if signaling or waiting fails.
        pending_skin_transfer.emplace(std::move(transfer));
        execute_closed(commands);
        const auto copy_fence = signal();
        wait(copy_fence);

        auto readback = std::move(pending_skin_transfer->output);
        pending_skin_transfer.reset();
        MappedReadback map{readback.Get()};
        const D3D12_RANGE read{0, static_cast<SIZE_T>(bytes)};
        void* mapped{};
        check(readback->Map(0, &read, &mapped), "map skinned vertex GPU readback", device.Get(), "E_SKIN_READBACK_GPU");
        map.data = static_cast<const std::byte*>(mapped);
        SkinReadback result{expected_tick, mesh_draw, frame.fence, copy_fence};
        result.positions_m.resize(source.vertex_count);
        for (std::size_t i = 0; i < result.positions_m.size(); ++i) {
            auto& position = result.positions_m[i];
            std::memcpy(position.data(), map.data + i * sizeof(contracts::RenderVertex)
                + offsetof(contracts::RenderVertex, position), position.size() * sizeof(float));
            if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2])) {
                fail("E_SKIN_READBACK_GPU", "GPU skinned output contains a non-finite position");
            }
        }
        return result;
    }

    template<class Sink>
    void capture(Sink consume)
    {
        check_thread();
        if (!has_image) fail("E_DX12_CAPTURE", "render at least one frame before capturing");
        const auto description = color->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64 size{};
        device->GetCopyableFootprints(&description, 0, 1, 0, &layout, nullptr, nullptr, &size);
        if (!size || size == std::numeric_limits<UINT64>::max()) fail("E_DX12_CAPTURE", "invalid read-back size");
        auto readback = resource(D3D12_HEAP_TYPE_READBACK, buffer_description(size), D3D12_RESOURCE_STATE_COPY_DEST);
        Frame copy;
        open_commands(copy);
        const auto to_copy = transition(color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        copy.commands->ResourceBarrier(1, &to_copy);
        D3D12_TEXTURE_COPY_LOCATION from{}, into{};
        from.pResource = color.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        into.pResource = readback.Get();
        into.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        into.PlacedFootprint = layout;
        copy.commands->CopyTextureRegion(&into, 0, 0, 0, &from, nullptr);
        const auto to_render = transition(color.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        copy.commands->ResourceBarrier(1, &to_render);
        execute(copy.commands.Get());
        flush();

        MappedReadback map{readback.Get()};
        const D3D12_RANGE read{0, static_cast<SIZE_T>(size)};
        void* mapped{};
        check(readback->Map(0, &read, &mapped), "map GPU read-back", device.Get());
        map.data = static_cast<const std::byte*>(mapped);
        consume(map.data + layout.Offset, layout.Footprint.RowPitch, width, height);
    }
};

Dx12Renderer::Dx12Renderer(std::unique_ptr<State> state) : state_(std::move(state)) {}
Dx12Renderer::Dx12Renderer(Dx12Renderer&&) noexcept = default;
Dx12Renderer& Dx12Renderer::operator=(Dx12Renderer&&) noexcept = default;
Dx12Renderer::~Dx12Renderer() = default;

Result<Dx12Renderer> Dx12Renderer::create(void* hwnd, unsigned width, unsigned height,
                                        bool debug_layer, std::string_view source, bool software_dx12)
{
    try {
        auto state = std::make_unique<State>();
        state->initialize(static_cast<HWND>(hwnd), width, height, debug_layer, source, software_dx12);
        return Dx12Renderer{std::move(state)};
    } catch (const Failure& failure) {
        return std::unexpected(failure.info);
    } catch (const std::exception& failure) {
        return std::unexpected(Diagnostic{"E_DX12", failure.what(), {}});
    }
}

Result<void> Dx12Renderer::resize(unsigned width, unsigned height)
{
    return attempt(state_->stopped, [&] { state_->resize(width, height); });
}

Result<void> Dx12Renderer::initialize_compositor(Dx12Compositor& compositor)
{
    return attempt(state_->stopped, [&] {
        state_->check_thread();
        compositor.initialize(state_->device.Get(), state_->queue.Get(), frame_count);
    });
}

Result<void> Dx12Renderer::draw(const contracts::RenderSnapshot& snapshot, bool vsync, Dx12Compositor* compositor)
{
    return attempt(state_->stopped, [&] { state_->render(snapshot, vsync, compositor); });
}

Result<void> Dx12Renderer::install_scene_pipeline(const RenderGraph& graph, std::string_view shader)
{
    return attempt(state_->stopped, [&] {
        state_->check_thread();
        auto& scene = state_->scene_backend();
        scene.install(graph, shader);
        state_->styled_scene = false;
        state_->metrics.pipeline_generation = scene.pipeline_generation();
    });
}

Result<void> Dx12Renderer::install_style_pipeline(const RenderGraph& graph, SceneStyleShaders shaders)
{
    return attempt(state_->stopped, [&] {
        state_->check_thread();
        auto& scene = state_->scene_backend();
        scene.install(graph, {}, shaders);
        state_->styled_scene = true;
        state_->metrics.pipeline_generation = scene.pipeline_generation();
    });
}

Result<SkinReadback> Dx12Renderer::readback_skin(std::uint64_t expected_tick, std::size_t mesh_draw)
{
    SkinReadback result;
    const auto status = attempt(state_->stopped, [&] { result = state_->readback_skin(expected_tick, mesh_draw); });
    if (!status) return std::unexpected(status.error());
    return result;
}

Result<void> Dx12Renderer::capture_bmp(const std::filesystem::path& destination)
{
    auto result = attempt(state_->stopped, [&] {
        state_->capture([&](const std::byte* data, std::size_t pitch, unsigned width, unsigned height) {
            write_bmp(destination, data, pitch, width, height);
        });
    });
    if (!result && result.error().code == "E_DX12_CAPTURE") {
        const auto path = destination.u8string();
        result.error().path.assign(path.begin(), path.end());
    }
    return result;
}

#ifdef MAHA_DEVELOPMENT_OVERLAY
Result<Dx12Preview> Dx12Preview::capture_bmp(Dx12Renderer& renderer, std::span<std::byte> output,
                                            unsigned max_width, unsigned max_height)
{
    Dx12Preview preview;
    const auto status = attempt(renderer.state_->stopped, [&] {
        if (!max_width || !max_height) fail("E_DX12_CAPTURE", "Empty preview bounds");
        renderer.state_->capture([&](const std::byte* data, std::size_t pitch, unsigned width, unsigned height) {
            const auto scale = std::min({1.0, double(max_width) / width, double(max_height) / height});
            preview.width = std::max(1u, static_cast<unsigned>(std::round(width * scale)));
            preview.height = std::max(1u, static_cast<unsigned>(std::round(height * scale)));
            const auto [header, info] = bmp_headers(preview.width, preview.height);
            if (header.bfSize > output.size()) fail("E_DX12_CAPTURE", "Preview buffer is too small");
            std::memcpy(output.data(), &header, sizeof(header));
            std::memcpy(output.data() + sizeof(header), &info, sizeof(info));
            auto* pixel = output.data() + header.bfOffBits;
            for (unsigned y = 0; y < preview.height; ++y) {
                const auto* row = data + pitch * (y * height / preview.height);
                for (unsigned x = 0; x < preview.width; ++x) {
                    const auto* source = row + (x * width / preview.width) * 4;
                    pixel[0] = source[2];
                    pixel[1] = source[1];
                    pixel[2] = source[0];
                    pixel[3] = source[3];
                    pixel += 4;
                }
            }
            preview.bytes = header.bfSize;
        });
    });
    if (!status) return std::unexpected(status.error());
    return preview;
}
#endif

Result<void> Dx12Renderer::wait_idle()
{
    return attempt(state_->stopped, [&] {
        state_->check_thread();
        state_->flush();
    });
}

Result<void> Dx12Renderer::begin_measurement()
{
    return attempt(state_->stopped, [&] { state_->begin_measurement(); });
}

Result<Dx12Measurement> Dx12Renderer::end_measurement()
{
    Dx12Measurement measurement;
    const auto status = attempt(state_->stopped, [&] { measurement = state_->end_measurement(); });
    if (!status) return std::unexpected(status.error());
    return measurement;
}

Dx12Stats Dx12Renderer::stats() const
{
    auto metrics = state_->metrics;
    metrics.completed_fence = state_->fence->GetCompletedValue();
    return metrics;
}

std::vector<Diagnostic> Dx12Renderer::validation_errors() const
{
    std::vector<Diagnostic> errors;
    const auto& queue = state_->info_queue;
    if (!queue) return errors;
    const UINT64 messages = queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 index = 0; index < messages; ++index) {
        SIZE_T bytes{};
        if (FAILED(queue->GetMessage(index, nullptr, &bytes)) || !bytes) continue;
        std::vector<std::byte> buffer(bytes);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        if (FAILED(queue->GetMessage(index, message, &bytes))) continue;
        if (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
            message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) {
            errors.push_back({"E_DX12_VALIDATION", message->pDescription, std::to_string(message->ID)});
        }
    }
    return errors;
}

}
