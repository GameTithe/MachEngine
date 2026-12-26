"""Bounded preflight for the self-contained GLB subset produced by blender_finish."""
import hashlib
import io
import math
import struct

from PIL import Image

from pipeline import check_glb, verify_export


MAX_BYTES = 128 * 1024 * 1024
_COMPONENTS = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}
_DIMS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


class InvalidAsset(ValueError):
    def __init__(self, code, problem):
        super().__init__(problem)
        self.code = code


def _uint(value):
    if type(value) is not int or value < 0:
        raise ValueError("Invalid glTF integer")
    return value


def _get(items, index):
    return items[_uint(index)]


class _Accessor:
    def __init__(self, spec, views):
        self.count = _uint(spec["count"])
        self.kind = spec["type"]
        self.component = spec["componentType"]
        self.normalized = spec.get("normalized", False)
        self.values = struct.Struct("<" + str(_DIMS[self.kind]) + _COMPONENTS[self.component])
        self.data, stride = _get(views, spec["bufferView"])
        self.stride = stride or self.values.size
        self.start = _uint(spec.get("byteOffset", 0))
        end = self.start + self.stride * (self.count - 1) + self.values.size
        if ("sparse" in spec or self.count == 0 or not self.values.size <= self.stride <= 252
                or end > len(self.data) or self.count > 3_000_000):
            raise ValueError("Invalid accessor bounds")

    def __iter__(self):
        for i in range(self.count):
            yield self.values.unpack_from(self.data, self.start + self.stride * i)


def _images(doc, views):
    size = 0
    textures = []
    for image in doc.get("images", []):
        if "uri" in image:
            raise InvalidAsset("external_data", "외부 텍스처 없이 이미지를 포함한 GLB가 필요합니다.")
        data, _ = _get(views, image["bufferView"])
        try:
            with Image.open(io.BytesIO(data), formats=["PNG", "JPEG"]) as source:
                size += source.width * source.height
                if size > 64_000_000 or Image.MIME[source.format] != image["mimeType"]:
                    raise ValueError("Invalid embedded image")
                source.load()
                alpha = 255
                if "A" in source.getbands() or "transparency" in source.info:
                    alpha = source.convert("RGBA").getchannel("A").getextrema()[1]
                textures.append((source.width, source.height, hashlib.sha256(data).hexdigest(), alpha))
        except (OSError, Image.DecompressionBombError, ValueError, KeyError, SyntaxError) as exc:
            raise InvalidAsset("texture_invalid", "내장 텍스처의 형식, 해상도 또는 파일 내용을 확인하세요.") from exc
    for texture in doc.get("textures", []):
        _get(textures, texture["source"])
    return textures


def _base_texture(doc, primitive, images):
    if "material" not in primitive:
        return False
    material = _get(doc["materials"], primitive["material"])
    pbr = material.get("pbrMetallicRoughness", {})
    for block in (material, pbr):
        for key, binding in block.items():
            if key.endswith("Texture"):
                try:
                    _get(doc["textures"], binding["index"])
                    if "TEXCOORD_" + str(_uint(binding.get("texCoord", 0))) not in primitive["attributes"]:
                        raise InvalidAsset("uv_missing", "텍스처에 필요한 UV 좌표가 없습니다.")
                except (IndexError, KeyError) as exc:
                    raise InvalidAsset("texture_missing", "재질이 참조하는 텍스처를 찾을 수 없습니다.") from exc
    color = pbr.get("baseColorFactor", [1, 1, 1, 1])
    if len(color) != 4 or not all(0 <= channel <= 1 for channel in color):
        raise ValueError("Invalid base color")
    alpha = color[3]
    if "baseColorTexture" in pbr:
        texture = doc["textures"][pbr["baseColorTexture"]["index"]]
        alpha *= images[texture["source"]][3] / 255
    mode = material.get("alphaMode", "OPAQUE")
    if (mode == "BLEND" and alpha == 0) or (mode == "MASK" and alpha < material.get("alphaCutoff", 0.5)):
        raise InvalidAsset("texture_invisible", "기본색 텍스처 또는 재질이 완전히 투명합니다.")
    return "baseColorTexture" in pbr


def _scene(doc):
    # A finished asset has one scene with one instance of each mesh. Reject cycles,
    # hidden meshes and instancing that would defeat the triangle limit on import.
    nodes = doc["nodes"]
    if not 1 <= len(nodes) <= 1024 or len(doc["scenes"]) != 1:
        raise ValueError("Invalid asset scene")
    scene = _get(doc["scenes"], doc.get("scene", 0))
    stack = list(scene["nodes"])
    visited, meshes = set(), []
    while stack:
        index = stack.pop()
        node = _get(nodes, index)
        if not isinstance(node.get("name", ""), str):
            raise ValueError("Invalid node name")
        if index in visited:
            raise ValueError("Repeated scene node")
        visited.add(index)
        stack.extend(node.get("children", []))
        if "mesh" in node:
            _get(doc["meshes"], node["mesh"])
            meshes.append(node["mesh"])
        for key, size in (("scale", 3), ("translation", 3), ("rotation", 4), ("matrix", 16)):
            if key in node and (len(node[key]) != size or not all(math.isfinite(x) for x in node[key])):
                raise ValueError("Invalid node transform")
    if len(visited) != len(nodes) or sorted(meshes) != list(range(len(doc["meshes"]))):
        raise ValueError("Expected all exported meshes in one scene")
    return nodes


def _views(data, doc):
    if len(doc["buffers"]) != 1 or "uri" in doc["buffers"][0]:
        raise InvalidAsset("external_data", "외부 버퍼 없이 데이터를 포함한 GLB가 필요합니다.")
    size = struct.unpack_from("<I", data, 12)[0]
    length, kind = struct.unpack_from("<I4s", data, 20 + size)
    binary = memoryview(data)[28 + size:]
    content = _uint(doc["buffers"][0]["byteLength"])
    if kind != b"BIN\0" or length != len(binary) or not 0 <= length - content <= 3:
        raise ValueError("Invalid GLB binary chunk")
    views = []
    for view in doc["bufferViews"]:
        start = _uint(view.get("byteOffset", 0))
        end = start + _uint(view["byteLength"])
        if view["buffer"] != 0 or not start < end <= content:
            raise ValueError("Invalid buffer view")
        views.append((binary[start:end], _uint(view.get("byteStride", 0))))
    return views


def same_bindings(before, after):
    """Repair must keep texture assignments, the skin hierarchy and the rest pose."""
    old, new = check_glb(before), check_glb(after)

    def contract(doc):
        slots = [[p.get("material") for p in m["primitives"]] for m in doc["meshes"]]
        sources = [t["source"] for t in doc.get("textures", [])]
        nodes = [(n.get("name"), n.get("mesh"), n.get("children", [])) for n in doc["nodes"]]
        joints = [s["joints"] for s in doc.get("skins", [])]
        return slots, doc.get("materials", []), sources, nodes, joints

    def bind_pose(data, doc):
        idx = doc["skins"][0].get("inverseBindMatrices")
        if idx is None:
            return []
        return [v for row in _Accessor(doc["accessors"][idx], _views(data, doc)) for v in row]

    # The repair exporter intentionally handles only the generator's static/bind-pose subset.
    if old.get("animations") or any(p.get("targets") for m in old["meshes"] for p in m["primitives"]):
        return False
    if contract(old) != contract(new):
        return False
    if not old.get("skins"):
        return True
    a, b = bind_pose(before, old), bind_pose(after, new)
    return len(a) == len(b) and all(math.isclose(x, y, abs_tol=1e-4) for x, y in zip(a, b))


def preflight(data, rig=None):
    """Validate references and actual binary values before Blender sees the file."""
    if not 20 <= len(data) <= MAX_BYTES or struct.unpack_from("<I", data, 12)[0] > 8 * 1024 * 1024:
        raise ValueError("Invalid GLB size")
    doc = check_glb(data)
    if doc["asset"]["version"] != "2.0" or doc.get("extensionsRequired"):
        raise ValueError("Unsupported GLB format")
    views = _views(data, doc)
    images = _images(doc, views)
    access = [_Accessor(a, views) for a in doc["accessors"]]
    if sum(a.count * a.values.size for a in access) > MAX_BYTES * 2:
        raise ValueError("Excessive overlapping accessor data")
    for a in access:
        if a.component == 5126 and any(not math.isfinite(x) for row in a for x in row):
            raise InvalidAsset("nonfinite", "메시·UV·리그 데이터에 유효하지 않은 숫자가 있습니다.")
    nodes = _scene(doc)
    skinned = bool(doc.get("skins"))
    if rig is not None and skinned != rig:
        raise InvalidAsset("rig_mismatch", "예상한 골격과 GLB의 스킨 구성이 다릅니다.")
    triangles = verify_export(doc, skinned)
    if triangles > 1_000_000:
        raise InvalidAsset("triangle_limit", "검사 상한인 100만 삼각형을 초과했습니다.")
    bones = []
    if skinned:
        skin = doc["skins"][0]
        bones = [_get(nodes, index).get("name", "") for index in skin["joints"]]
        if len(set(bones)) != len(bones) or not all(bones):
            raise ValueError("Invalid bone names")
        if "inverseBindMatrices" in skin:
            matrices = _get(access, skin["inverseBindMatrices"])
            if matrices.count != len(bones) or matrices.kind != "MAT4" or matrices.component != 5126:
                raise ValueError("Invalid skin bind matrices")

    normal_errors = untextured = loose = 0
    normal_meshes = set()
    names = {n["mesh"]: n.get("name") for n in nodes if "mesh" in n}
    for index, mesh in enumerate(doc["meshes"]):
        name = names[index] or mesh.get("name", "")
        for primitive in mesh["primitives"]:
            attrs = primitive["attributes"]
            pos = _get(access, attrs["POSITION"])
            faces = _get(access, primitive["indices"])
            if (pos.kind != "VEC3" or pos.component != 5126 or faces.kind != "SCALAR"
                    or faces.component not in (5121, 5123, 5125)
                    or any(_get(access, a).count != pos.count for a in attrs.values())):
                raise ValueError("Invalid mesh attributes")
            indices = {idx for idx, in faces}
            if not indices or max(indices) >= pos.count:
                raise InvalidAsset("bad_index", "삼각형에 존재하지 않는 정점 번호가 있습니다.")
            loose += pos.count - len(indices)
            if "NORMAL" in attrs:
                normals = _get(access, attrs["NORMAL"])
                if normals.kind != "VEC3" or normals.component != 5126:
                    raise ValueError("Invalid normal accessor")
                count = sum(abs(math.hypot(*n) - 1.0) > 0.01 for n in normals)
                if count:
                    normal_errors += count
                    normal_meshes.add(name)
            for key, accessor in attrs.items():
                if key.startswith("TEXCOORD_"):
                    uv = _get(access, accessor)
                    if uv.kind != "VEC2" or not (uv.component == 5126 or
                                                uv.component in (5121, 5123) and uv.normalized):
                        raise InvalidAsset("uv_invalid", "UV 좌표의 형식이 올바르지 않습니다.")
            if skinned:
                joints = _get(access, attrs["JOINTS_0"])
                weights = _get(access, attrs["WEIGHTS_0"])
                weight_sum = {5121: 255, 5123: 65535}.get(weights.component, 1)
                if (joints.kind != "VEC4" or joints.component not in (5121, 5123)
                        or weights.kind != "VEC4" or not (weights.component == 5126 or
                                                         weight_sum != 1 and weights.normalized)
                        or any(min(row) < 0 or max(row) >= len(bones) for row in joints)
                        or any(min(row) < 0 or abs(sum(row) / weight_sum - 1) > 0.01 for row in weights)):
                    raise InvalidAsset("skin_weights", "잘못된 골격 인덱스 또는 가중치가 있습니다.")
            if not _base_texture(doc, primitive, images):
                untextured += 1
    return {"triangles": triangles, "rig": skinned, "joints": sorted(bones),
            "materials": len(doc.get("materials", [])), "textures": len(images),
            "texture_sizes": [[w, h] for w, h, _, _ in images],
            "texture_ids": [key for _, _, key, _ in images], "untextured": untextured,
            "invalid_normal_meshes": sorted(normal_meshes),
            "invalid_normals": normal_errors, "unreferenced_vertices": loose}
