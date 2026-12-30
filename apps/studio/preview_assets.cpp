#include "preview_assets.hpp"
#include "engine/assets/render_asset.hpp"
#include "engine/modules/resolver.hpp"
#include "modules/maha.assets/importers/gltf.hpp"
#include <cgltf.h>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>

namespace maha::studio::preview {
namespace {
using kernel::Mat4;
using kernel::Vec4;
using modules::Json;
using Microsoft::WRL::ComPtr;

void check_local_file(const fs::path& path)
{
    if (!path.is_absolute() || path.root_name().native().size() != 2 ||
        path.native().find(L'\0') != std::wstring::npos ||
        path.relative_path().native().find_first_of(L":*?<>|\"") != std::wstring::npos)
        throw std::runtime_error("로컬 파일만 미리 볼 수 있습니다.");
    const auto drive = GetDriveTypeW(path.root_path().c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE)
        throw std::runtime_error("로컬 파일만 미리 볼 수 있습니다.");
    auto part = path.root_path();
    for (const auto& name : path.relative_path()) {
        if (name.empty() || name.native().back() == L'.' || name.native().back() == L' ')
            throw std::runtime_error("파일 경로를 확인하세요.");
        part /= name;
        const auto attributes = GetFileAttributesW(part.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) throw std::runtime_error("파일을 열 수 없습니다.");
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
            throw std::runtime_error("연결된 폴더와 파일은 미리 볼 수 없습니다.");
    }
}

Stamp source_file(const fs::path& path)
{
    if (!path.is_absolute()) throw std::runtime_error("절대 경로가 필요합니다.");
    const auto file = path.lexically_normal();
    check_local_file(file);
    // Windows can return TEMP with an 8.3 alias. The importer compares against long paths.
    const auto root = fs::canonical(file.parent_path());
    const auto checked = assets::project_file(root, file.filename());
    return {checked, fs::last_write_time(checked), fs::file_size(checked)};
}

void check_model_inputs(const fs::path& source, std::string_view bytes)
{
    // Use the same parser before the importer opens sidecars. Preview-specific
    // filesystem restrictions must not invalidate existing AssetDB cook keys.
    cgltf_options options{};
    options.type = _wcsicmp(source.extension().c_str(), L".glb") == 0 ? cgltf_file_type_glb : cgltf_file_type_gltf;
    cgltf_data* parsed{};
    if (cgltf_parse(&options, bytes.data(), bytes.size(), &parsed) != cgltf_result_success || !parsed)
        throw std::runtime_error("glTF 모델 형식을 확인하세요.");
    const std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(parsed, &cgltf_free);
    const auto check_uri = [&](char* uri) {
        if (!uri || std::string_view(uri).starts_with("data:")) return;
        const auto length = cgltf_decode_uri(uri);
        const std::string_view value(uri, length);
        if (value.empty() || value.find('\0') != value.npos || value.find_first_of(":\\") != value.npos)
            throw std::runtime_error("모델에 연결된 파일 경로를 확인하세요.");
        const auto relative = fs::u8path(value).lexically_normal();
        if (relative.empty() || relative.has_root_path() || *relative.begin() == "..")
            throw std::runtime_error("모델 폴더 안의 파일만 참조할 수 있습니다.");
        check_local_file(source.parent_path() / relative);
    };
    for (cgltf_size i = 0; i < data->buffers_count; ++i) check_uri(data->buffers[i].uri);
    for (cgltf_size i = 0; i < data->images_count; ++i) check_uri(data->images[i].uri);
}

void check(HRESULT hr)
{
    if (FAILED(hr)) throw std::runtime_error("참조 이미지 디코딩 실패");
}

struct Apartment {
    Apartment() { check(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~Apartment() { CoUninitialize(); }
};

Float3 xyz(Vec4 p)
{
    Float3 result{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
    for (const auto v : result) {
        if (!std::isfinite(v) || std::abs(v) > 1e12f) throw std::runtime_error("모델 좌표 범위 초과");
    }
    return result;
}

Mat4 matrix(const Json& value)
{
    Mat4 result{};
    value.get_to(result.rows);
    return result;
}

struct Transform {
    Mat4 point, normal;
    float handedness{};
    explicit Transform(const Mat4& world) : point(world)
    {
        const auto inverse = kernel::inverse(world);
        if (!inverse) throw std::runtime_error("모델 변환 행렬을 확인하세요.");
        const auto& [a, b, c, translation] = world.rows;
        const auto determinant = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0])
                               + a[2] * (b[0] * c[1] - b[1] * c[0]);
        handedness = determinant < 0 ? -1.0f : 1.0f;
        for (auto i = 0; i < 3; ++i)
            for (auto j = 0; j < 3; ++j) normal.rows[i][j] = inverse->rows[j][i];
    }
};

struct Rig {
    std::vector<Transform> joints;
};

std::vector<Rig> rest_pose(const Json& document, const std::vector<assets::RenderPart>& parts, Info& info)
{
    const auto& nodes = document.at("nodes");
    const auto& skins = document.at("skins");
    std::vector<Rig> rigs(skins.size());
    if (skins.empty()) return rigs;

    std::vector<Mat4> world(nodes.size());
    std::vector<std::vector<std::size_t>> children(nodes.size());
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        world[i] = matrix(nodes[i].at("local"));
        if (nodes[i].contains("parent")) children.at(nodes[i].at("parent").get<std::size_t>()).push_back(i);
        else order.push_back(i);
    }
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto parent = order[i];
        for (auto child : children[parent]) {
            world[child] = world[child] * world[parent];
            order.push_back(child);
        }
    }
    if (order.size() != nodes.size()) throw std::runtime_error("순환된 스켈레톤입니다.");

    for (const auto& part : parts) {
        if (!part.skin) continue;
        auto& rig = rigs.at(*part.skin);
        if (!rig.joints.empty()) continue;
        const auto& skin = skins.at(*part.skin);
        const auto joints = skin.at("joints").get<std::vector<std::size_t>>();
        const std::set<std::size_t> active(joints.begin(), joints.end());
        if (info.bones.size() + joints.size() > 2048) throw std::runtime_error("관절 표시 한도 초과");
        for (std::size_t i = 0; i < joints.size(); ++i) {
            const auto node = joints[i];
            rig.joints.emplace_back(matrix(skin.at("inverse_bind").at(i)) * world.at(node));
            auto parent = node;
            while (nodes.at(parent).contains("parent")) {
                parent = nodes[parent].at("parent").get<std::size_t>();
                if (active.contains(parent)) break;
            }
            if (!active.contains(parent)) parent = node;
            const Vec4 origin{0, 0, 0, 1};
            info.bones.emplace_back(xyz(origin * world.at(parent)), xyz(origin * world.at(node)));
        }
    }
    return rigs;
}

Vertex place(const contracts::RenderVertex& source, const Transform& bind, const Rig* rig)
{
    const Vec4 p{source.position[0], source.position[1], source.position[2], 1};
    const Vec4 n{source.normal[0], source.normal[1], source.normal[2], 0};
    const Vec4 t{source.tangent[0], source.tangent[1], source.tangent[2], 0};
    Vec4 position{}, normal{}, tangent{};
    float handedness{};
    const auto accumulate = [](Vec4& out, const Vec4& v, double weight) {
        out.x += v.x * weight;
        out.y += v.y * weight;
        out.z += v.z * weight;
    };
    for (std::size_t i = 0; i < (rig ? 4u : 1u); ++i) {
        const float weight = rig ? source.weights[i] : 1.0f;
        if (weight == 0) continue;
        const auto& transform = rig ? rig->joints.at(source.joints[i]) : bind;
        handedness += weight * transform.handedness;
        accumulate(position, p * transform.point, weight);
        accumulate(normal, n * transform.normal, weight);
        accumulate(tangent, t * transform.point, weight);
    }
    const auto direction = xyz(tangent);
    const float sign = handedness < 0 ? -source.tangent[3] : source.tangent[3];
    return {xyz(position), xyz(normal), {direction[0], direction[1], direction[2], sign},
            source.color, source.uv0, source.uv1};
}
}

bool Stamp::changed() const
{
    check_local_file(file);
    std::error_code ec;
    const auto time = fs::last_write_time(file, ec);
    if (ec || time != written) return true;
    return fs::file_size(file, ec) != size || ec;
}

Image load_image(const fs::path& file, unsigned max_size)
{
    const auto source = source_file(file);
    auto data = assets::read_file(source.file, 32u << 20);
    if (!data.starts_with("\x89PNG\r\n\x1a\n") && !data.starts_with("\xff\xd8\xff"))
        throw std::runtime_error("PNG, JPEG 형식을 지원합니다.");

    Apartment apartment;
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IWICStream> stream;
    check(factory->CreateStream(&stream));
    check(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(data.data()), static_cast<DWORD>(data.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder));
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame));
    UINT width{}, height{};
    check(frame->GetSize(&width, &height));
    if (!width || !height || width > 8192 || height > 8192 || std::uint64_t(width) * height > 32 * 1024 * 1024)
        throw std::runtime_error("이미지 크기 한도 초과");

    ComPtr<IWICBitmapSource> scaled = frame;
    max_size = std::clamp(max_size, 32u, 1536u);
    if (const auto span = std::max(width, height); span > max_size) {
        width = std::max(1u, width * max_size / span);
        height = std::max(1u, height * max_size / span);
        ComPtr<IWICBitmapScaler> scaler;
        check(factory->CreateBitmapScaler(&scaler));
        check(scaler->Initialize(frame.Get(), width, height, WICBitmapInterpolationModeFant));
        scaled = scaler;
    }
    ComPtr<IWICFormatConverter> converter;
    check(factory->CreateFormatConverter(&converter));
    check(converter->Initialize(scaled.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom));
    Image result{{}, source};
    auto& mip = result.pixels.mips.emplace_back();
    mip.width = width;
    mip.height = height;
    mip.rgba.resize(width * height * 4);
    check(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(mip.rgba.size()), mip.rgba.data()));
    return result;
}

Model load_model(const fs::path& file, unsigned max_texture)
{
    Model output;
    auto& info = output.info;
    const auto source = source_file(file);
    info.sources.push_back(source);
    const auto& path = source.file;
    const auto bytes = assets::read_file(path, 64u << 20);
    check_model_inputs(path, bytes);
    auto imported = assets::import_gltf(path.parent_path(), path, bytes, {{"materials", Json::array()}}, "pbr");
    for (const auto& dep : imported.dependencies) {
        const auto buffer = path.parent_path() / fs::u8path(dep.at("path").get<std::string>());
        info.sources.push_back(source_file(buffer));
    }

    // In-memory imports keep cgltf's signed texcoord instead of the unsigned index
    // produced by loading the cooked JSON from disk.
    for (auto& material : imported.document.at("materials")) {
        for (auto& binding : material["common"]["textures"])
            binding["uv"] = binding.at("uv").get<unsigned>();
        auto& pbr = material["variants"]["pbr"];
        if (pbr.contains("metallic_roughness_texture")) {
            auto& uv = pbr["metallic_roughness_texture"].at("uv");
            uv = uv.get<unsigned>();
        }
    }
    const assets::ReadyAsset ready{
        {{"asset_id", assets::path_text(path.filename())}, {"asset_sha256", modules::sha256(bytes)},
         {"pixels_sha256", modules::sha256(imported.pixels)}},
        std::move(imported.document), std::move(imported.pixels)};
    const auto mesh = assets::load_render_asset(ready);
    const auto pose = rest_pose(ready.metadata, mesh.parts, info);
    if (mesh.parts.size() > 1024 || mesh.geometry->textures.size() > 64)
        throw std::runtime_error("미리보기 메시 또는 텍스처 개수 한도 초과");
    Float3 low, high;
    low.fill(std::numeric_limits<float>::max());
    high.fill(std::numeric_limits<float>::lowest());
    for (const auto& part : mesh.parts) {
        const auto& primitive = mesh.geometry->primitives.at(part.primitive);
        const auto& material = mesh.geometry->materials.at(primitive.material);
        if (output.vertices.size() + primitive.vertices.size() > 500000 ||
            output.indices.size() + primitive.indices.size() > 3000000)
            throw std::runtime_error("미리보기 정점 또는 삼각형 개수 한도 초과");
        const Transform bind(part.skin ? Mat4::identity() : part.bind_world);
        const auto* rig = part.skin ? &pose.at(*part.skin) : nullptr;
        const auto base = static_cast<unsigned>(output.vertices.size());
        output.batches.push_back({static_cast<unsigned>(output.indices.size()),
                                  static_cast<unsigned>(primitive.indices.size()), material});
        for (const auto idx : primitive.indices) output.indices.push_back(idx + base);
        for (const auto& src : primitive.vertices) {
            const auto vertex = place(src, bind, rig);
            const auto& uv = material.base_color_texture && material.base_color_texture->uv_set == 1 ? src.uv1 : src.uv0;
            info.has_uv |= uv != Float2{};
            for (auto axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], vertex.position[axis]);
                high[axis] = std::max(high[axis], vertex.position[axis]);
            }
            output.vertices.push_back(vertex);
        }
    }
    for (auto axis = 0; axis < 3; ++axis) info.center[axis] = (low[axis] + high[axis]) * 0.5f;
    for (const auto& vertex : output.vertices) {
        const auto& p = vertex.position;
        info.radius = std::max(info.radius, std::hypot(p[0] - info.center[0], p[1] - info.center[1], p[2] - info.center[2]));
    }
    if (!std::isfinite(info.radius) || info.radius <= 1e-8f) throw std::runtime_error("미리보기 메시가 비어 있습니다.");
    info.parts = static_cast<unsigned>(output.batches.size());
    info.triangles = static_cast<unsigned>(output.indices.size() / 3);
    info.textures = static_cast<unsigned>(mesh.geometry->textures.size());
    const auto budget = max_texture <= 512 ? (16u << 20) : (64u << 20);
    max_texture = std::clamp(max_texture, 32u, 2048u);
    for (;;) {
        info.texture_bytes = 0;
        for (const auto& texture : mesh.geometry->textures)
            for (const auto& mip : texture.mips)
                if (std::max(mip.width, mip.height) <= max_texture) info.texture_bytes += mip.rgba.size();
        if (info.texture_bytes <= budget || max_texture <= 32) break;
        max_texture /= 2;
    }
    for (const auto& src : mesh.geometry->textures) {
        const auto& top = src.mips.at(0);
        info.texture_size = std::max({info.texture_size, top.width, top.height});
        auto& texture = output.textures.emplace_back();
        texture.srgb = src.srgb;
        for (const auto& mip : src.mips)
            if (std::max(mip.width, mip.height) <= max_texture) texture.mips.push_back(mip);
        const auto& mip = texture.mips.at(0);
        info.display_texture_size = std::max({info.display_texture_size, mip.width, mip.height});
    }
    return output;
}

}
