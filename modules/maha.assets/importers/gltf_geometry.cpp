#include "modules/maha.assets/importers/gltf_detail.hpp"

#include "engine/kernel/kernel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <optional>
#include <queue>
#include <set>
#include <string_view>

namespace maha::assets::detail {
namespace {

using kernel::Mat4;
using kernel::Vec3;

struct Attribute {
    const cgltf_accessor* accessor{};
    std::vector<float> data;
};

const cgltf_accessor* find(const cgltf_primitive& primitive, cgltf_attribute_type semantic, int index, std::string_view path)
{
    const cgltf_accessor* found{};
    for (std::size_t i = 0; i < primitive.attributes_count; ++i) {
        const auto& attribute = primitive.attributes[i];
        if (attribute.type != semantic || attribute.index != index) continue;
        if (found || !attribute.data) fail("E_ASSET_MESH", path, "Invalid or duplicate mesh attribute");
        found = attribute.data;
    }
    return found;
}

bool unsigned_component(cgltf_component_type type)
{
    return type == cgltf_component_type_r_8u || type == cgltf_component_type_r_16u;
}

Attribute attribute(const cgltf_primitive& primitive, cgltf_attribute_type semantic, int index,
    cgltf_type shape, std::size_t count, std::string_view path)
{
    const auto* input = find(primitive, semantic, index, path);
    if (!input) return {};
    const bool integer = unsigned_component(input->component_type);
    const bool scalar_float = input->component_type == cgltf_component_type_r_32f && !input->normalized;
    bool supported = scalar_float;
    if (semantic == cgltf_attribute_type_joints) supported = integer && !input->normalized;
    if (semantic == cgltf_attribute_type_weights || semantic == cgltf_attribute_type_texcoord || semantic == cgltf_attribute_type_color) {
        supported = scalar_float || (integer && input->normalized);
    }
    if (!supported || input->type != shape || input->count != count) {
        fail("E_ASSET_MESH", path, "Mesh accessor type or count does not match its semantic");
    }
    return {input, values(*input, path)};
}

double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Vec3 cross(Vec3 a, Vec3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

Vec3 normal(const Vec3 value, std::string_view path)
{
    const auto length = std::sqrt(dot(value, value));
    if (std::abs(length - 1) > 0.01) fail("E_ASSET_MESH", path, "Expected a normalized normal or tangent");
    return {value.x / length, value.y / length, value.z / length};
}

Vec3 at3(const std::vector<float>& data, std::size_t index)
{
    const auto base = index * 3;
    return {data[base], data[base + 1], data[base + 2]};
}

Json vector(Vec3 value) { return {value.x, value.y, value.z}; }

std::vector<std::uint32_t> read_indices(const cgltf_primitive& primitive, std::size_t count, std::string_view path)
{
    std::vector<std::uint32_t> indices(primitive.indices ? primitive.indices->count : count);
    if (indices.size() % 3) fail("E_ASSET_MESH", path, "TRIANGLES require a multiple of three indices");
    if (primitive.indices) {
        const auto& accessor = *primitive.indices;
        if (accessor.normalized || (!unsigned_component(accessor.component_type) && accessor.component_type != cgltf_component_type_r_32u)) {
            fail("E_ASSET_MESH", path, "Indices must be unsigned integers");
        }
        const auto data = values(accessor, path);
        for (std::size_t i = 0; i < data.size(); ++i) {
            if (data[i] < 0 || data[i] >= static_cast<double>(count)) fail("E_ASSET_MESH", path, "Index exceeds vertex count");
            indices[i] = static_cast<std::uint32_t>(data[i]);
        }
    } else {
        std::ranges::iota(indices, 0U);
    }
    return indices;
}

void add_uv(std::set<int>& required, const Json& textures)
{
    for (const auto& binding : textures) required.insert(binding.at("uv").get<int>());
}

std::vector<std::array<double, 4>> generate_tangents(const std::vector<float>& positions,
    const std::vector<float>& normals, const std::vector<float>& texcoords, const std::vector<std::uint32_t>& indices,
    std::string_view path)
{
    const auto count = positions.size() / 3;
    std::vector<Vec3> tangent(count), bitangent(count);

    for (std::size_t i = 0; i < indices.size(); i += 3) {
        const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
        const auto p = at3(positions, a), q = at3(positions, b), r = at3(positions, c);
        const Vec3 e1{q.x - p.x, q.y - p.y, q.z - p.z}, e2{r.x - p.x, r.y - p.y, r.z - p.z};
        const auto s1 = double(texcoords[b * 2]) - texcoords[a * 2], t1 = double(texcoords[b * 2 + 1]) - texcoords[a * 2 + 1];
        const auto s2 = double(texcoords[c * 2]) - texcoords[a * 2], t2 = double(texcoords[c * 2 + 1]) - texcoords[a * 2 + 1];
        const auto denominator = s1 * t2 - s2 * t1;
        if (std::abs(denominator) < 1e-12) continue;
        const Vec3 along{
            (t2 * e1.x - t1 * e2.x) / denominator, (t2 * e1.y - t1 * e2.y) / denominator, (t2 * e1.z - t1 * e2.z) / denominator};
        const Vec3 across{
            (s1 * e2.x - s2 * e1.x) / denominator, (s1 * e2.y - s2 * e1.y) / denominator, (s1 * e2.z - s2 * e1.z) / denominator};
        for (const auto vertex : {a, b, c}) {
            auto& t = tangent[vertex];
            t = {t.x + along.x, t.y + along.y, t.z + along.z};
            auto& bt = bitangent[vertex];
            bt = {bt.x + across.x, bt.y + across.y, bt.z + across.z};
        }
    }

    std::vector<std::array<double, 4>> result;
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto n = normal(at3(normals, i), path);
        const auto t = tangent[i];
        const auto offset = dot(n, t);
        auto orthogonal = Vec3{t.x - n.x * offset, t.y - n.y * offset, t.z - n.z * offset};
        auto length = std::sqrt(dot(orthogonal, orthogonal));
        if (length < 1e-12) {
            orthogonal = cross(n, std::abs(n.x) < 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0});
            length = std::sqrt(dot(orthogonal, orthogonal));
        }
        const Vec3 unit_tangent{orthogonal.x / length, orthogonal.y / length, orthogonal.z / length};
        const auto direction = dot(cross(n, unit_tangent), bitangent[i]) < 0 ? -1.0 : 1.0;
        result.push_back({unit_tangent.x, unit_tangent.y, unit_tangent.z, direction});
    }
    return result;
}

struct Influences {
    Json joints = Json::array();
    Json weights = Json::array();
    std::size_t maximum_joint{};
    double maximum_deviation{};
};

Influences read_influences(const Attribute& joints, const Attribute& weights, std::size_t count, std::string_view path)
{
    if (!joints.accessor || !weights.accessor) fail("E_ASSET_SKIN", path, "Skin requires both JOINTS_0 and WEIGHTS_0");
    const auto type = weights.accessor->component_type;
    const double tolerance = type == cgltf_component_type_r_8u ? 2.001 / 255
        : type == cgltf_component_type_r_16u ? 2.001 / 65535 : 0.0001;
    Influences result;
    for (std::size_t i = 0; i < count; ++i) {
        std::array<std::size_t, 4> ids{};
        std::array<double, 4> amounts{};
        for (std::size_t j = 0; j < 4; ++j) {
            ids[j] = static_cast<std::size_t>(joints.data[i * 4 + j]);
            amounts[j] = weights.data[i * 4 + j];
            if (amounts[j] < 0 || amounts[j] > 1) fail("E_ASSET_SKIN", path, "Skin weight outside [0, 1]");
            for (std::size_t prior = 0; prior < j && amounts[j] > 0; ++prior) {
                if (ids[prior] == ids[j] && amounts[prior] > 0) fail("E_ASSET_SKIN", path, "A weighted joint is duplicated");
            }
            result.maximum_joint = std::max(result.maximum_joint, ids[j]);
        }
        const double sum = std::accumulate(amounts.begin(), amounts.end(), 0.0);
        const auto error = std::abs(1 - sum);
        if (sum <= 0 || error > tolerance) fail("E_ASSET_SKIN", path, "Skin weights must sum to one within quantization tolerance");
        result.maximum_deviation = std::max(result.maximum_deviation, error);
        for (auto& value : amounts) value /= sum;
        result.joints.push_back(ids);
        result.weights.push_back(amounts);
    }
    return result;
}

Json primitive(const cgltf_data& model, const cgltf_primitive& source, const Json& materials,
    std::size_t& total_vertices, std::string_view path)
{
    if (source.type != cgltf_primitive_type_triangles || source.targets_count
        || (source.has_draco_mesh_compression && !source.attributes_count)) {
        fail("E_ASSET_MESH", path, "Expected a core TRIANGLES primitive without morph targets");
    }
    const auto* position_source = find(source, cgltf_attribute_type_position, 0, path);
    if (!position_source || !position_source->has_min || !position_source->has_max) {
        fail("E_ASSET_MESH", path, "POSITION requires declared bounds");
    }
    const auto count = position_source->count;
    if (count > max_elements - total_vertices) fail("E_ASSET_MESH", path, "Asset vertex limit exceeded");
    total_vertices += count;
    const auto positions = attribute(source, cgltf_attribute_type_position, 0, cgltf_type_vec3, count, path);
    const auto normals = attribute(source, cgltf_attribute_type_normal, 0, cgltf_type_vec3, count, path);
    if (!normals.accessor) fail("E_ASSET_MESH", path, "Cooked primitives require NORMAL");
    const auto tangents = attribute(source, cgltf_attribute_type_tangent, 0, cgltf_type_vec4, count, path);
    auto indices = read_indices(source, count, path);

    const auto material_index = source.material ? cgltf_material_index(&model, source.material) : model.materials_count;
    const auto& material = materials.at(material_index);
    const auto& textures = material.at("common").at("textures");
    const auto& pbr = material.at("variants").at("pbr");
    std::set<int> uv_sets;
    add_uv(uv_sets, textures);
    if (pbr.contains("metallic_roughness_texture")) uv_sets.insert(pbr.at("metallic_roughness_texture").at("uv").get<int>());
    std::map<int, Attribute> texcoords;
    for (const auto index : uv_sets) {
        auto uv = attribute(source, cgltf_attribute_type_texcoord, index, cgltf_type_vec2, count, path);
        if (!uv.accessor) fail("E_ASSET_TEXTURE", path, "Material refers to a missing TEXCOORD set");
        texcoords.emplace(index, std::move(uv));
    }

    const auto* color_source = find(source, cgltf_attribute_type_color, 0, path);
    const auto colors = color_source ? attribute(source, cgltf_attribute_type_color, 0,
        color_source->type == cgltf_type_vec3 ? cgltf_type_vec3 : cgltf_type_vec4, count, path) : Attribute{};
    auto generated = (!tangents.accessor && textures.contains("normal"))
        ? generate_tangents(positions.data, normals.data, texcoords.at(textures.at("normal").at("uv").get<int>()).data, indices, path)
        : std::vector<std::array<double, 4>>{};

    Json vertices = Json::array();
    for (std::size_t i = 0; i < count; ++i) {
        const auto point = at3(positions.data, i);
        const std::array values{point.x, point.y, point.z};
        for (std::size_t axis = 0; axis < values.size(); ++axis) {
            if (!std::isfinite(position_source->min[axis]) || !std::isfinite(position_source->max[axis])
                || values[axis] < position_source->min[axis] || values[axis] > position_source->max[axis]) {
                fail("E_ASSET_MESH", path, "POSITION falls outside declared bounds");
            }
        }
        Json vertex{{"position", vector(kernel::gltf_to_world(point))},
            {"normal", vector(kernel::gltf_to_world(normal(at3(normals.data, i), path)))}};
        if (tangents.accessor || !generated.empty()) {
            const auto tangent = tangents.accessor
                ? std::array<double, 4>{tangents.data[i * 4], tangents.data[i * 4 + 1], tangents.data[i * 4 + 2], tangents.data[i * 4 + 3]}
                : generated[i];
            if (tangent[3] != 1 && tangent[3] != -1) fail("E_ASSET_MESH", path, "Tangent handedness must be +1 or -1");
            const auto t = kernel::gltf_to_world(normal({tangent[0], tangent[1], tangent[2]}, path));
            vertex["tangent"] = {t.x, t.y, t.z, -tangent[3]};
        }
        for (const auto& [set, uv] : texcoords) vertex["uv"][std::to_string(set)] = {uv.data[i * 2], uv.data[i * 2 + 1]};
        if (colors.accessor) {
            const auto channels = cgltf_num_components(colors.accessor->type);
            std::array<float, 4> color{1, 1, 1, 1};
            for (std::size_t channel = 0; channel < channels; ++channel) {
                color[channel] = colors.data[i * channels + channel];
                if (color[channel] < 0 || color[channel] > 1) fail("E_ASSET_MESH", path, "Vertex colors must be linear [0, 1]");
            }
            vertex["color"] = color;
        }
        vertices.push_back(std::move(vertex));
    }

    // The glTF-to-Maha basis reflects one axis, reversing front-face winding.
    for (std::size_t i = 0; i < indices.size(); i += 3) std::swap(indices[i + 1], indices[i + 2]);
    Json result{{"material", material_index}, {"vertices", std::move(vertices)}, {"indices", indices}};
    const auto joints = attribute(source, cgltf_attribute_type_joints, 0, cgltf_type_vec4, count, path);
    const auto weights = attribute(source, cgltf_attribute_type_weights, 0, cgltf_type_vec4, count, path);
    for (std::size_t i = 0; i < source.attributes_count; ++i) {
        const auto& field = source.attributes[i];
        if (field.index != 0 && (field.type == cgltf_attribute_type_joints || field.type == cgltf_attribute_type_weights)) {
            fail("E_ASSET_SKIN", path, "Cooked vertices support one four-influence skin set");
        }
    }
    if (joints.accessor || weights.accessor) {
        auto skin = read_influences(joints, weights, count, path);
        result["skin"] = {{"joints", std::move(skin.joints)}, {"weights", std::move(skin.weights)},
            {"max_joint", skin.maximum_joint}, {"maximum_weight_adjustment", skin.maximum_deviation}};
    }
    return result;
}

Mat4 convert_matrix(std::span<const float, 16> components, std::string_view path)
{
    Mat4 input;
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            const auto value = components[row * 4 + column];
            if (!std::isfinite(value)) fail("E_ASSET_TRANSFORM", path, "Matrix components must be finite");
            input.rows[row][column] = value;
        }
    }
    if (input.rows[0][3] != 0 || input.rows[1][3] != 0 || input.rows[2][3] != 0 || input.rows[3][3] != 1) {
        fail("E_ASSET_TRANSFORM", path, "Expected an affine matrix");
    }
    static const auto basis = [] {
        auto transform = Mat4::identity();
        const auto x = kernel::gltf_to_world({1, 0, 0});
        const auto y = kernel::gltf_to_world({0, 1, 0});
        const auto z = kernel::gltf_to_world({0, 0, 1});
        transform.rows[0] = {x.x, x.y, x.z, 0};
        transform.rows[1] = {y.x, y.y, y.z, 0};
        transform.rows[2] = {z.x, z.y, z.z, 0};
        return transform;
    }();
    static const auto inverse_basis = kernel::inverse(basis).value();
    // Column-major glTF bytes already give the transposed row-vector form when read as rows.
    return inverse_basis * input * basis;
}

double determinant(const Mat4& matrix)
{
    const Vec3 x{matrix.rows[0][0], matrix.rows[0][1], matrix.rows[0][2]};
    const Vec3 y{matrix.rows[1][0], matrix.rows[1][1], matrix.rows[1][2]};
    const Vec3 z{matrix.rows[2][0], matrix.rows[2][1], matrix.rows[2][2]};
    return dot(x, cross(y, z));
}

} // namespace

Json cook_meshes(const cgltf_data& data, const Json& materials)
{
    std::size_t total_vertices{};
    Json meshes = Json::array();
    for (std::size_t index = 0; index < data.meshes_count; ++index) {
        const auto& mesh = data.meshes[index];
        const auto path = std::string("/meshes/") + std::to_string(index) + "/primitives";
        if (!mesh.primitives_count) fail("E_ASSET_MESH", path, "Mesh has no primitives");
        Json primitives = Json::array();
        for (std::size_t item = 0; item < mesh.primitives_count; ++item) {
            primitives.push_back(primitive(data, mesh.primitives[item], materials, total_vertices, path + "/" + std::to_string(item)));
        }
        meshes.push_back({{"primitives", std::move(primitives)}});
    }
    return meshes;
}

Json cook_skins(const cgltf_data& data)
{
    Json skins = Json::array();
    for (std::size_t index = 0; index < data.skins_count; ++index) {
        const auto path = std::string("/skins/") + std::to_string(index);
        const auto& skin = data.skins[index];
        if (!skin.joints_count || skin.joints_count > 128) fail("E_ASSET_SKIN", path, "Expected 1 to 128 skin joints");
        std::vector<std::size_t> joints;
        std::set<std::size_t> unique;
        for (std::size_t joint = 0; joint < skin.joints_count; ++joint) {
            const auto* node = skin.joints[joint];
            if (!node) fail("E_ASSET_SKIN", path, "Missing joint node");
            const auto id = cgltf_node_index(&data, node);
            if (!unique.insert(id).second) fail("E_ASSET_SKIN", path, "Duplicate joint node");
            if (skin.skeleton) {
                while (node && node != skin.skeleton) node = node->parent;
                if (!node) fail("E_ASSET_SKIN", path, "Skeleton root must be an ancestor of its joints");
            }
            joints.push_back(id);
        }
        Json inverse_bind = Json::array();
        const auto* accessor = skin.inverse_bind_matrices;
        std::vector<float> matrices;
        if (accessor) {
            if (accessor->type != cgltf_type_mat4 || accessor->component_type != cgltf_component_type_r_32f
                || accessor->normalized || accessor->count < skin.joints_count) {
                fail("E_ASSET_SKIN", path, "Inverse binds require one float MAT4 per joint");
            }
            matrices = values(*accessor, path);
        }
        for (std::size_t joint = 0; joint < skin.joints_count; ++joint) {
            const auto matrix = accessor ? convert_matrix(std::span<const float, 16>(matrices.data() + joint * 16, 16), path)
                                         : Mat4::identity();
            if (!kernel::inverse(matrix)) fail("E_ASSET_SKIN", path, "Inverse bind is singular");
            inverse_bind.push_back(matrix.rows);
        }
        Json output{{"joints", joints}, {"inverse_bind", std::move(inverse_bind)}};
        if (skin.skeleton) output["skeleton"] = cgltf_node_index(&data, skin.skeleton);
        skins.push_back(std::move(output));
    }
    return skins;
}

static bool is_head(const char* name)
{
    if (!name) return false;
    const std::string_view value{name};
    return value == "Head" || value == "head" || value == "HEAD" || value == "mixamorig:Head";
}

Json cook_nodes(const cgltf_data& data, const Json& meshes, const Json& skins)
{
    Json nodes = Json::array();
    std::queue<std::size_t> roots;
    for (std::size_t index = 0; index < data.nodes_count; ++index) {
        const auto path = std::string("/nodes/") + std::to_string(index);
        const auto& node = data.nodes[index];
        if (node.has_mesh_gpu_instancing || node.weights_count || (node.skin && !node.mesh)) {
            fail("E_ASSET_TRANSFORM", path, "Invalid skin attachment or unsupported node geometry");
        }
        if (node.has_rotation) {
            const auto& q = node.rotation;
            const double length = std::hypot(std::hypot(q[0], q[1]), std::hypot(q[2], q[3]));
            if (!std::isfinite(length) || std::abs(length - 1) > 0.0001) fail("E_ASSET_TRANSFORM", path, "Node quaternion is not normalized");
        }
        std::array<float, 16> matrix{};
        cgltf_node_transform_local(&node, matrix.data());
        const auto transform = convert_matrix(matrix, path);
        const auto parity = determinant(transform);
        if (!std::isfinite(parity)) fail("E_ASSET_TRANSFORM", path, "Node determinant is not finite");
        Json output{{"local", transform.rows}, {"local_mirrored", parity < 0}};
        if (!node.has_matrix) output["rest_trs"] = rest_transform(node, path);
        if (node.parent) output["parent"] = cgltf_node_index(&data, node.parent);
        else roots.push(index);
        if (node.mesh) {
            output["mesh"] = cgltf_mesh_index(&data, node.mesh);
            if (is_head(node.name) || is_head(node.mesh->name)) output["head_mesh"] = true;
        }
        if (node.skin) {
            const auto skin_index = cgltf_skin_index(&data, node.skin);
            const auto joint_count = skins.at(skin_index).at("joints").size();
            for (const auto& primitive : meshes.at(cgltf_mesh_index(&data, node.mesh)).at("primitives")) {
                if (!primitive.contains("skin") || primitive.at("skin").at("max_joint").get<std::size_t>() >= joint_count) {
                    fail("E_ASSET_SKIN", path, "Skinned primitive is missing weights or has an out-of-range joint");
                }
            }
            output["skin"] = skin_index;
            for (std::size_t joint = 0; joint < joint_count; ++joint) {
                if (is_head(node.skin->joints[joint]->name)) {
                    output["head_joint"] = joint;
                    break;
                }
            }
        }
        nodes.push_back(std::move(output));
    }

    std::size_t visited{};
    while (!roots.empty()) {
        const auto index = roots.front();
        roots.pop();
        ++visited;
        const auto& node = data.nodes[index];
        const auto mirrored_parent = node.parent && nodes.at(cgltf_node_index(&data, node.parent)).at("mirrored").get<bool>();
        nodes[index]["mirrored"] = mirrored_parent != nodes.at(index).at("local_mirrored").get<bool>();
        for (std::size_t child = 0; child < node.children_count; ++child) roots.push(cgltf_node_index(&data, node.children[child]));
    }
    if (visited != data.nodes_count) fail("E_ASSET_TRANSFORM", "/nodes", "Node hierarchy contains a cycle");
    return nodes;
}

} // namespace maha::assets::detail
