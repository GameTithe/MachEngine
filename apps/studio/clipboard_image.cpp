#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <imgui.h>
#include <imgui_stdlib.h>
#include "clipboard_image.hpp"
#include "engine/kernel/kernel.hpp"

namespace maha::studio {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT hr)
{
    if (FAILED(hr)) throw std::runtime_error("이미지를 읽거나 저장할 수 없습니다.");
}

struct Imaging {
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ComPtr<IWICImagingFactory> factory;
    ~Imaging() {
        factory.Reset();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
    void init() {
        if (apartment != RPC_E_CHANGED_MODE) check(apartment);
        check(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
    }
    Attachment save(IWICBitmapSource* source) {
        auto image = std::make_shared<ClipboardImage>();
        check(source->GetSize(&image->width,&image->height));
        if (!image->width || !image->height || image->width > 8192 || image->height > 8192 ||
            image->width * image->height > 24000000)
            throw std::runtime_error("한 변 8192px, 전체 2400만 화소까지 가능합니다.");
        image->file = std::filesystem::temp_directory_path() / ("mach-" + kernel::Uuid::generate().str() + ".png");
        ComPtr<IWICStream> stream;
        check(factory->CreateStream(&stream));
        check(stream->InitializeFromFilename(image->file.c_str(),GENERIC_WRITE));
        ComPtr<IWICBitmapEncoder> encoder;
        check(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder));
        check(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache));
        ComPtr<IWICBitmapFrameEncode> frame;
        check(encoder->CreateNewFrame(&frame,nullptr));
        check(frame->Initialize(nullptr));
        check(frame->SetSize(image->width,image->height));
        auto format = GUID_WICPixelFormat32bppBGRA;
        check(frame->SetPixelFormat(&format));
        ComPtr<IWICBitmapSource> converted;
        check(WICConvertBitmapSource(format,source,&converted));
        check(frame->WriteSource(converted.Get(),nullptr));
        check(frame->Commit());
        check(encoder->Commit());
        frame.Reset();
        encoder.Reset();
        stream.Reset();
        if (std::filesystem::file_size(image->file) > 32 * 1024 * 1024)
            throw std::runtime_error("이미지를 32 MB 이하로 줄여 주세요.");
        return image;
    }
};
}

ClipboardImage::~ClipboardImage()
{
    std::error_code ec;
    if (!file.empty()) std::filesystem::remove(file,ec);
}

Attachment bitmap_image(void* bitmap)
{
    Imaging imaging;
    imaging.init();
    ComPtr<IWICBitmap> source;
    check(imaging.factory->CreateBitmapFromHBITMAP(static_cast<HBITMAP>(bitmap),nullptr,WICBitmapIgnoreAlpha,&source));
    return imaging.save(source.Get());
}

Attachment png_image(void* data)
{
    const auto size = GlobalSize(data);
    if (!size || size > 32 * 1024 * 1024) return {};
    auto bytes = static_cast<BYTE*>(GlobalLock(data));
    if (!bytes) return {};
    struct Unlock { HANDLE handle; ~Unlock() { GlobalUnlock(handle); } } unlock{data};
    Imaging imaging;
    imaging.init();
    ComPtr<IWICStream> stream;
    check(imaging.factory->CreateStream(&stream));
    check(stream->InitializeFromMemory(bytes,static_cast<DWORD>(size)));
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(imaging.factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnDemand,&decoder)))
        return {};
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0,&frame));
    return imaging.save(frame.Get());
}

Attachment clipboard_image()
{
    static const UINT png = RegisterClipboardFormatW(L"PNG");
    if (!IsClipboardFormatAvailable(png) && !IsClipboardFormatAvailable(CF_BITMAP)) return {};
    if (!OpenClipboard(nullptr)) throw std::runtime_error("클립보드를 열 수 없습니다. 다시 시도해 주세요.");
    struct Close { ~Close() { CloseClipboard(); } } close;
    if (auto data = GetClipboardData(png)) {
        if (auto image = png_image(data)) return image;
    }
    // Windows synthesizes CF_BITMAP for DIB and DIBV5 screenshots.
    if (auto bitmap = GetClipboardData(CF_BITMAP)) return bitmap_image(bitmap);
    throw std::runtime_error("이미지 형식 또는 크기를 확인해 주세요.");
}

void PromptPaste::input(std::string& prompt, float height)
{
    // ImGui requests clipboard text only for an actual paste in the focused field.
    auto& io = ImGui::GetPlatformIO();
    struct Hook {
        PromptPaste& paste;
        decltype(io.Platform_GetClipboardTextFn) text;
    } hook{*this,io.Platform_GetClipboardTextFn};
    static thread_local Hook* active;
    struct Restore {
        ~Restore() {
            ImGui::GetPlatformIO().Platform_GetClipboardTextFn = active->text;
            active = nullptr;
        }
    } restore;
    active = &hook;
    io.Platform_GetClipboardTextFn = [](ImGuiContext* ctx) -> const char* {
        auto& paste = active->paste;
        try {
            paste.error.clear();
            if (auto attachment = paste.read()) {
                paste.image = std::move(attachment);
                return nullptr;
            }
        } catch (const std::exception& e) {
            paste.error = e.what();
            return nullptr;
        }
        return active->text ? active->text(ctx) : nullptr;
    };
    ImGui::InputTextMultiline("##prompt",&prompt,{-1,height},ImGuiInputTextFlags_AllowTabInput);
}
}
