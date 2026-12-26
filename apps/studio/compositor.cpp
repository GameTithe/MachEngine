#include "compositor.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <imgui_impl_dx12.h>
#include <format>
#include <stdexcept>
#include <vector>
#include <algorithm>
#include <cstring>

namespace maha::studio {
namespace {
using Microsoft::WRL::ComPtr;

void require(HRESULT result)
{
    if (FAILED(result)) throw std::runtime_error(std::format("DX12/WIC {:#x}", static_cast<unsigned>(result)));
}

D3D12_RESOURCE_BARRIER barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER result{};
    result.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    result.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return result;
}
}

struct Compositor::Data {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12DescriptorHeap> views;
    ComPtr<ID3D12DescriptorHeap> targets;
    UINT srv_size{}, rtv_size{};
    std::vector<UINT> free;
    bool initialized{}, has_scene{};
};

Compositor::Compositor() : data_(std::make_unique<Data>()) {}
Compositor::~Compositor()
{
    if (data_->initialized) ImGui_ImplDX12_Shutdown();
}

void Compositor::initialize(ID3D12Device* device, ID3D12CommandQueue* queue, unsigned frame_count)
{
    auto& data = *data_;
    data.device = device;
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    constexpr UINT imgui_descriptors = 128;
    heap.NumDescriptors = imgui_descriptors + ModelPreview::descriptor_count;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    require(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&data.views)));
    data.srv_size = device->GetDescriptorHandleIncrementSize(heap.Type);
    // Slot zero is the editor's live scene, valid until a fence-drained resize.
    data.free.reserve(imgui_descriptors);
    for (auto slot = imgui_descriptors; slot > 1; --slot) data.free.push_back(slot - 1);
    preview_.initialize(device, data.views.Get(), imgui_descriptors, frame_count);
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = frame_count;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    require(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&data.targets)));
    data.rtv_size = device->GetDescriptorHandleIncrementSize(heap.Type);
    ImGui_ImplDX12_InitInfo info;
    info.Device = device;
    info.CommandQueue = queue;
    info.NumFramesInFlight = static_cast<int>(frame_count);
    info.RTVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    info.UserData = &data;
    info.SrvDescriptorHeap = data.views.Get();
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* context, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                                    D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
        auto& pool = *static_cast<Data*>(context->UserData);
        if (pool.free.empty()) throw std::runtime_error("ImGui descriptor capacity exceeded");
        auto offset = pool.free.back() * pool.srv_size;
        pool.free.pop_back();
        cpu->ptr = pool.views->GetCPUDescriptorHandleForHeapStart().ptr + offset;
        gpu->ptr = pool.views->GetGPUDescriptorHandleForHeapStart().ptr + offset;
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* context, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                   D3D12_GPU_DESCRIPTOR_HANDLE) {
        auto& pool = *static_cast<Data*>(context->UserData);
        pool.free.push_back(static_cast<UINT>((cpu.ptr - pool.views->GetCPUDescriptorHandleForHeapStart().ptr) / pool.srv_size));
    };
    if (!ImGui_ImplDX12_Init(&info)) throw std::runtime_error("MachStudio DX12 initialization failed");
    data.initialized = true;
}

void Compositor::resized() { data_->has_scene = false; }
ImTextureID Compositor::texture() const { return data_->views->GetGPUDescriptorHandleForHeapStart().ptr; }

void Compositor::record(ID3D12GraphicsCommandList* list, ID3D12Resource* scene,
                        ID3D12Resource* back, unsigned frame)
{
    auto& data = *data_;
    preview_.record(list, frame);
    if (!data.has_scene) {
        data.device->CreateShaderResourceView(scene, nullptr, data.views->GetCPUDescriptorHandleForHeapStart());
        data.has_scene = true;
    }
    auto rtv = data.targets->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(frame) * data.rtv_size;
    data.device->CreateRenderTargetView(back, nullptr, rtv);
    constexpr auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr auto present = D3D12_RESOURCE_STATE_PRESENT;
    constexpr auto sample = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    const D3D12_RESOURCE_BARRIER begin[]{barrier(scene, rt, sample), barrier(back, present, rt)};
    list->ResourceBarrier(2, begin);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    constexpr float background[]{0.055f, 0.068f, 0.086f, 1.0f};
    list->ClearRenderTargetView(rtv, background, 0, nullptr);
    ID3D12DescriptorHeap* heaps[]{data.views.Get()};
    list->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), list);
    if (capture_ui) {
        // Capture only the editor swap chain. Other desktop windows must never enter an AI observation.
        constexpr auto dest = D3D12_RESOURCE_STATE_COPY_DEST;
        constexpr auto src = D3D12_RESOURCE_STATE_COPY_SOURCE;
        const D3D12_RESOURCE_BARRIER copy[]{barrier(scene, sample, dest), barrier(back, rt, src)};
        list->ResourceBarrier(2, copy);
        list->CopyResource(scene, back);
        const D3D12_RESOURCE_BARRIER end[]{barrier(scene, dest, rt), barrier(back, src, present)};
        list->ResourceBarrier(2, end);
    } else {
        const D3D12_RESOURCE_BARRIER end[]{barrier(scene, sample, rt), barrier(back, rt, present)};
        list->ResourceBarrier(2, end);
    }
}

namespace {
struct Pixels {
    std::size_t offset{};
    unsigned w{}, h{};
    explicit Pixels(std::span<const std::byte> source)
    {
        BITMAPFILEHEADER file{};
        BITMAPINFOHEADER info{};
        if (source.size() < sizeof(file) + sizeof(info)) throw std::runtime_error("Incomplete game capture");
        std::memcpy(&file, source.data(), sizeof(file));
        std::memcpy(&info, source.data() + sizeof(file), sizeof(info));
        if (file.bfType != 0x4D42 || info.biCompression != BI_RGB || info.biBitCount != 32 ||
            info.biWidth < 1 || info.biWidth > 4096 || info.biHeight >= 0 || info.biHeight < -4096 ||
            file.bfOffBits + std::size_t(info.biWidth) * unsigned(-info.biHeight) * 4 > source.size())
            throw std::runtime_error("Unsupported preview format");
        offset = file.bfOffBits;
        w = unsigned(info.biWidth);
        h = unsigned(-info.biHeight);
    }
};
}

void read_editor_bmp(render::Dx12Renderer& renderer, unsigned width, unsigned height, std::vector<std::byte>& image)
{
    constexpr unsigned max_w = 3840, max_h = 2160;
    const auto bytes = 64 + std::min(max_w, width) * std::min(max_h, height) * 4;
    if (image.size() < bytes) image.resize(bytes);
    const auto captured = render::Dx12Preview::capture_bmp(renderer, image, max_w, max_h);
    if (!captured) throw std::runtime_error(captured.error().message);
}

std::string encode_png(std::span<std::byte> image, unsigned width, unsigned height,
                       std::span<const std::byte> game, Region region)
{
    const Pixels ui(image);
    auto* dest = image.data() + ui.offset;
    if (!game.empty() && region.width > 0 && region.height > 0) {
        // The game owns a child HWND, so merge only its readback into the editor image.
        const Pixels child(game);
        const auto x0 = int(std::round(region.x * double(ui.w) / width));
        const auto y0 = int(std::round(region.y * double(ui.h) / height));
        const auto w = int(std::round(region.width * double(ui.w) / width));
        const auto h = int(std::round(region.height * double(ui.h) / height));
        for (int y = std::max(y0, 0); y < std::min(int(ui.h), y0 + h); ++y) {
            for (int x = std::max(x0, 0); x < std::min(int(ui.w), x0 + w); ++x) {
                const auto src = ((y - y0) * child.h / h * child.w + (x - x0) * child.w / w) * 4;
                std::memcpy(dest + (y * ui.w + x) * 4, game.data() + child.offset + src, 4);
            }
        }
    }
    // WIC interfaces belong to the encoding worker's apartment.
    require(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    struct Apartment {
        ~Apartment() { CoUninitialize(); }
    } apartment;
    ComPtr<IWICImagingFactory> factory;
    require(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IWICBitmap> frame;
    require(factory->CreateBitmapFromMemory(ui.w, ui.h, GUID_WICPixelFormat32bppBGRA, ui.w * 4, ui.w * ui.h * 4,
        reinterpret_cast<BYTE*>(dest), &frame));
    ComPtr<IWICFormatConverter> rgb;
    require(factory->CreateFormatConverter(&rgb));
    require(rgb->Initialize(frame.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                             WICBitmapPaletteTypeCustom));
    ComPtr<IStream> memory;
    require(CreateStreamOnHGlobal(nullptr, TRUE, &memory));
    ComPtr<IWICBitmapEncoder> encoder;
    require(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
    require(encoder->Initialize(memory.Get(), WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> out;
    require(encoder->CreateNewFrame(&out, nullptr));
    require(out->Initialize(nullptr));
    UINT w, h;
    require(frame->GetSize(&w, &h));
    require(out->SetSize(w, h));
    auto format = GUID_WICPixelFormat24bppBGR;
    require(out->SetPixelFormat(&format));
    require(out->WriteSource(rgb.Get(), nullptr));
    require(out->Commit());
    require(encoder->Commit());
    STATSTG stat{};
    require(memory->Stat(&stat, STATFLAG_NONAME));
    if (stat.cbSize.QuadPart > 23 * 1024 * 1024) throw std::runtime_error("Frame exceeds pipe limit");
    std::string bytes(static_cast<std::size_t>(stat.cbSize.QuadPart), '\0');
    require(memory->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG n{};
    require(memory->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &n));
    if (n != bytes.size()) throw std::runtime_error("Incomplete PNG frame");
    return bytes;
}

std::string encode_base64(std::string_view bytes)
{
    DWORD size{};
    const auto* input = reinterpret_cast<const BYTE*>(bytes.data());
    const auto length = static_cast<DWORD>(bytes.size());
    constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
    if (!CryptBinaryToStringA(input, length, flags, nullptr, &size)) throw std::runtime_error("Frame encoding failed");
    std::string result(size, '\0');
    if (!CryptBinaryToStringA(input, length, flags, result.data(), &size)) throw std::runtime_error("Frame encoding failed");
    result.resize(size);
    return result;
}

}
