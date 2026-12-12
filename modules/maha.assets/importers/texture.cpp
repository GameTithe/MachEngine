#include "modules/maha.assets/importers/texture.hpp"

#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace maha::assets {
namespace {

using Microsoft::WRL::ComPtr;
using modules::Json;

struct Image {
    unsigned width{};
    unsigned height{};
    std::vector<std::uint8_t> pixels;
};

[[noreturn]] void texture_error(std::string_view source, std::string_view message)
{
    throw modules::ValidationError("E_ASSET_TEXTURE", std::string(source), std::string(message));
}

void check(HRESULT result, std::string_view source, std::string_view message)
{
    if (FAILED(result)) texture_error(source, message);
}

class ComApartment {
public:
    explicit ComApartment(std::string_view source)
    {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), source, "Cannot initialize Windows Imaging Component");
    }

    ~ComApartment() { CoUninitialize(); }
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
};

std::string_view image_mime(std::string_view encoded)
{
    if (encoded.starts_with(std::string_view("\x89PNG\x0D\x0A\x1A\x0A", 8))) return "image/png";
    if (encoded.starts_with(std::string_view("\xFF\xD8\xFF", 3))) return "image/jpeg";
    return {};
}

Image decode(std::string_view encoded, std::string_view mime_type, std::string_view source)
{
    constexpr unsigned max_dimension = 8192;
    constexpr unsigned max_pixels = 16 * 1024 * 1024;
    constexpr std::size_t max_encoded_size = 64 * 1024 * 1024;
    const auto actual_mime = image_mime(encoded);
    if (actual_mime.empty() || (!mime_type.empty() && mime_type != actual_mime)
        || encoded.size() > max_encoded_size) {
        texture_error(source, "Expected a bounded PNG or JPEG matching its media type");
    }

    const ComApartment apartment(source);
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
        source, "Cannot open Windows image decoder factory");
    ComPtr<IWICStream> stream;
    check(factory->CreateStream(&stream), source, "Cannot open image data stream");
    auto* encoded_bytes = reinterpret_cast<BYTE*>(const_cast<char*>(encoded.data()));
    check(stream->InitializeFromMemory(encoded_bytes, static_cast<DWORD>(encoded.size())), source, "Cannot read image bytes");

    ComPtr<IWICBitmapDecoder> decoder;
    const auto& decoder_id = actual_mime == "image/png" ? CLSID_WICPngDecoder : CLSID_WICJpegDecoder;
    check(CoCreateInstance(decoder_id, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder)), source, "Cannot open PNG or JPEG decoder");
    check(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand), source, "Invalid PNG or JPEG");
    UINT frames{};
    check(decoder->GetFrameCount(&frames), source, "Cannot determine image frame count");
    if (frames != 1) texture_error(source, "Expected a single image frame");
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame), source, "Cannot read image frame");
    Image image;
    check(frame->GetSize(&image.width, &image.height), source, "Cannot determine image dimensions");
    if (!image.width || !image.height || image.width > max_dimension || image.height > max_dimension
        || image.width * image.height > max_pixels) {
        texture_error(source, "Image dimensions exceed cook limits");
    }

    ComPtr<IWICFormatConverter> converter;
    check(factory->CreateFormatConverter(&converter), source, "Cannot prepare RGBA8 conversion");
    check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
        nullptr, 0, WICBitmapPaletteTypeCustom), source, "Cannot convert image pixels to RGBA8");
    image.pixels.resize(static_cast<std::size_t>(image.width) * image.height * 4);
    check(converter->CopyPixels(nullptr, image.width * 4,
        static_cast<UINT>(image.pixels.size()), image.pixels.data()), source, "Cannot decode image pixels");
    return image;
}

double to_linear(double srgb)
{
    return srgb <= 0.04045 ? srgb / 12.92 : std::pow((srgb + 0.055) / 1.055, 2.4);
}

double to_srgb(double linear)
{
    return linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
}

bool srgb(TextureRole role)
{
    return role == TextureRole::base_color || role == TextureRole::emissive;
}

std::string_view role_name(TextureRole role)
{
    switch (role) {
    case TextureRole::base_color: return "base_color";
    case TextureRole::emissive: return "emissive";
    case TextureRole::normal: return "normal";
    case TextureRole::metallic_roughness: return "metallic_roughness";
    case TextureRole::occlusion: return "occlusion";
    }
    throw std::logic_error("Invalid texture role");
}

Image downsample(const Image& previous, TextureRole role)
{
    Image next{std::max(1U, previous.width / 2), std::max(1U, previous.height / 2)};
    next.pixels.resize(static_cast<std::size_t>(next.width) * next.height * 4);
    const bool nonlinear = srgb(role);
    for (unsigned y = 0; y < next.height; ++y) {
        for (unsigned x = 0; x < next.width; ++x) {
            const unsigned left = x * previous.width / next.width;
            const unsigned top = y * previous.height / next.height;
            const unsigned right = (x + 1) * previous.width / next.width;
            const unsigned bottom = (y + 1) * previous.height / next.height;
            std::array<double, 4> average{};
            for (unsigned old_y = top; old_y < bottom; ++old_y) {
                for (unsigned old_x = left; old_x < right; ++old_x) {
                    const auto* pixel = previous.pixels.data() + (old_y * previous.width + old_x) * 4;
                    for (unsigned channel = 0; channel < 4; ++channel) {
                        const double value = pixel[channel] / 255.0;
                        average[channel] += nonlinear && channel < 3 ? to_linear(value) : value;
                    }
                }
            }
            const unsigned samples = (right - left) * (bottom - top);
            for (auto& value : average) value /= samples;

            if (role == TextureRole::normal) {
                const double nx = 2 * average[0] - 1;
                const double ny = 2 * average[1] - 1;
                const double nz = 2 * average[2] - 1;
                const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (length > 1e-8) {
                    average[0] = (1 + nx / length) * 0.5;
                    average[1] = (1 + ny / length) * 0.5;
                    average[2] = (1 + nz / length) * 0.5;
                } else {
                    average[0] = average[1] = 0.5;
                    average[2] = 1;
                }
            }

            auto* output = next.pixels.data() + (y * next.width + x) * 4;
            for (unsigned channel = 0; channel < 4; ++channel) {
                auto value = nonlinear && channel < 3 ? to_srgb(average[channel]) : average[channel];
                output[channel] = static_cast<std::uint8_t>(std::lround(255 * std::clamp(value, 0.0, 1.0)));
            }
        }
    }
    return next;
}

} // namespace

Json cook_texture(std::string_view encoded, std::string_view mime_type, TextureRole role,
    std::string_view source, std::string& pixels)
{
    constexpr std::size_t max_cooked_bytes = 128 * 1024 * 1024;
    auto image = decode(encoded, mime_type, source);
    Json mips = Json::array();
    while (true) {
        if (image.pixels.size() > max_cooked_bytes - pixels.size()) texture_error(source, "Cooked textures exceed size limit");
        mips.push_back({{"width", image.width}, {"height", image.height}, {"offset", pixels.size()}, {"size", image.pixels.size()}});
        pixels.append(reinterpret_cast<const char*>(image.pixels.data()), image.pixels.size());
        if (image.width == 1 && image.height == 1) break;
        image = downsample(image, role);
    }

    Json result{{"role", role_name(role)}, {"mime_type", image_mime(encoded)}, {"format", "rgba8"},
        {"transfer", srgb(role) ? "srgb_rgb_linear_alpha" : "linear"}, {"mips", mips}};
    if (role == TextureRole::metallic_roughness) result["channels"] = {{"roughness", "G"}, {"metallic", "B"}};
    if (role == TextureRole::occlusion) result["channels"] = {{"occlusion", "R"}};
    return result;
}

} // namespace maha::assets
