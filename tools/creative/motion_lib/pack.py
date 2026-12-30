"""Add animation tracks without re-encoding or renumbering source geometry and textures."""

import json
import struct

import numpy as np
from mathutils import Matrix, Quaternion, Vector

PARENTS = {"Hips": None, "Spine": "Hips", "Neck": "Spine", "Head": "Neck"}
for side in (".L", ".R"):
    for base, chain in (("Hips", ("Thigh", "Shin", "Foot")), ("Spine", ("UpperArm", "Forearm", "Hand"))):
        for name in chain:
            PARENTS[name + side] = base
            base = name + side


def read(path):
    raw = path.read_bytes()
    if len(raw) < 28 or struct.unpack_from("<4sII", raw) != (b"glTF", 2, len(raw)):
        raise ValueError("GLB 2.0 캐릭터를 선택하세요.")
    size, kind = struct.unpack_from("<I4s", raw, 12)
    if kind != b"JSON" or size > 8 * 1024 * 1024 or size % 4 or size + 28 > len(raw):
        raise ValueError("잘못된 GLB 메타데이터입니다.")
    doc = json.loads(raw[20 : 20 + size])
    payload = raw[28 + size :]
    if (
        struct.unpack_from("<I4s", raw, 20 + size) != (len(payload), b"BIN\x00")
        or len(payload) % 4
        or len(doc["buffers"]) != 1
        or "uri" in doc["buffers"][0]
        or not 0 <= len(payload) - doc["buffers"][0]["byteLength"] <= 3
        or any("uri" in image for image in doc.get("images", []))
        or doc.get("extensionsRequired")
    ):
        raise ValueError("데이터와 텍스처가 내장된 캐릭터 GLB가 필요합니다.")
    if len(doc.get("skins", [])) != 1 or len(doc["skins"][0]["joints"]) != 16:
        raise ValueError("마하엔진 16관절 캐릭터를 선택하세요.")
    if not doc.get("meshes") or any(node.get("skin") != 0 for node in doc["nodes"] if "mesh" in node):
        raise ValueError("모든 메시가 캐릭터 스킨에 연결되어야 합니다.")
    return doc, payload


def array(doc, payload, index, kind):
    item = doc["accessors"][index]
    view = doc["bufferViews"][item["bufferView"]]
    width = {"VEC4": 4, "VEC3": 3, "MAT4": 16}[kind]
    dtype = np.dtype({5121: "u1", 5123: "<u2", 5126: "<f4"}[item["componentType"]])
    count = item["count"]
    start = view.get("byteOffset", 0)
    offset = item.get("byteOffset", 0)
    stride = view.get("byteStride", dtype.itemsize * width)
    if (
        item["type"] != kind
        or view["buffer"] != 0
        or type(count) is not int
        or "sparse" in item
        or not 0 < count <= 1_000_000
        or not width * dtype.itemsize <= stride <= 252
        or min(start, offset) < 0
        or offset + (count - 1) * stride + width * dtype.itemsize > view["byteLength"]
    ):
        raise ValueError("GLB 뼈 또는 메시 범위를 확인하세요.")
    values = np.ndarray(
        (count, width), dtype=dtype, buffer=payload, offset=start + offset, strides=(stride, dtype.itemsize)
    )
    if not np.isfinite(values).all():
        raise ValueError("모델에 잘못된 숫자가 있습니다.")
    return values / np.iinfo(dtype).max if item.get("normalized") else values


def bind(doc, payload):
    skin = doc["skins"][0]
    nodes = doc["nodes"]
    joints = {nodes[i]["name"]: i for i in skin["joints"]}
    if joints.keys() != PARENTS.keys():
        raise ValueError("마하엔진 Hips·Spine·Head·Hand·Foot 리그가 필요합니다.")
    matrices = array(doc, payload, skin["inverseBindMatrices"], "MAT4")
    if len(matrices) != 16:
        raise ValueError("역바인드 행렬이 16개 필요합니다.")
    transforms = {key: Matrix(row.reshape(4, 4).T).inverted() for key, row in zip(joints, matrices)}
    rest, rotations, directions = {}, {}, {}
    for name, i in joints.items():
        node = nodes[i]
        parent = PARENTS[name]
        if parent and i not in nodes[joints[parent]].get("children", []):
            raise ValueError("16관절 캐릭터의 관절 계층이 일치하지 않습니다.")
        matrix = transforms[name]
        if "matrix" in node or not np.allclose(matrix.to_scale(), 1, atol=0.0001):
            raise ValueError("크기와 회전이 적용된 TRS 뼈가 필요합니다.")
        # A re-export with an extra, non-identity root would otherwise shift
        # the hips twice when the game applies the skin palette.
        x, y, z, w = node.get("rotation", [0, 0, 0, 1])
        local = Matrix.LocRotScale(
            node.get("translation", [0, 0, 0]), Quaternion((w, x, y, z)), node.get("scale", [1, 1, 1])
        )
        expected = transforms[parent] @ local if parent else local
        if not np.allclose(matrix, expected, atol=0.0001):
            raise ValueError("기본 자세와 역바인드 행렬이 일치하지 않습니다.")
        rotation = matrix.to_quaternion().normalized()
        x, y, z = matrix.translation
        rest[name] = Vector((x, -z, y))
        x, y, z = rotation @ Vector((0, 1, 0))
        directions[name] = Vector((x, -z, y))
        rotations[name] = rotation
    if not 0.25 < rest["Hips"].z < 1.6 or rest["Hand.R"].x >= 0:
        raise ValueError("마하엔진 A포즈와 축 방향을 확인하세요.")
    return joints, rest, rotations, directions


def soles(doc, payload, joints, rest):
    # Measure actual support points once. At runtime each IK target only needs
    # a dot product with the vertical row of the foot rotation.
    points = {k: [] for k in ("Foot.L", "Foot.R")}
    names = list(joints)
    count = 0
    for mesh in doc["meshes"]:
        for primitive in mesh["primitives"]:
            attrs = primitive["attributes"]
            xyz = array(doc, payload, attrs["POSITION"], "VEC3")
            count += len(xyz)
            if count > 1_000_000:
                raise ValueError("캐릭터 정점 수가 너무 많습니다.")
            groups = array(doc, payload, attrs["JOINTS_0"], "VEC4")
            weights = array(doc, payload, attrs["WEIGHTS_0"], "VEC4")
            if len(groups) != len(xyz) or len(weights) != len(xyz):
                raise ValueError("스킨 가중치를 확인하세요.")
            for key, parts in points.items():
                mask = ((groups == names.index(key)) & (weights > 0.75)).any(axis=1)
                parts.append(xyz[mask])
    result = {}
    for name, parts in points.items():
        verts = np.concatenate(parts)
        if not len(verts):
            raise ValueError("양발에 스킨 가중치가 필요합니다.")
        result[name] = verts[:, [0, 2, 1]] * [1, -1, 1] - np.array(rest[name])
    return result


def _clip_arrays(frames, rotations):
    loc = np.asarray([[root.x, root.z, -root.y] for root, q, _ in frames], dtype="<f4")
    yield "Hips", "translation", loc
    for name, parent in PARENTS.items():
        samples = []
        for _, quats, _ in frames:
            # IK gives a world-space delta. Rebase it onto the original glTF
            # parent and rest rotations, keeping all child translations fixed.
            q = quats[parent].inverted() @ quats[name] if parent else quats[name]
            value = Quaternion((q.w, q.x, q.z, -q.y)) @ rotations[name]
            if parent:
                value = rotations[parent].inverted() @ value
            value.normalize()
            samples.append([value.x, value.y, value.z, value.w])
        keys = np.asarray(samples, dtype="<f4")
        # Use the shortest path across quaternion antipodes.
        flips = np.einsum("ij,ij->i", keys[1:], keys[:-1]) < 0
        keys[1:] *= np.cumprod(np.where(flips, -1, 1))[:, None]
        yield name, "rotation", keys


def write(path, doc, payload, joints, rotations, clips):
    # An earlier pack puts exactly one timestamp and 17 TRS streams per
    # clip at the end. Trim only that suffix on a repeat edit.
    old = doc.get("animations", [])
    accessors = doc["accessors"]
    views = doc["bufferViews"]
    n = 18 * len(clips)
    if [clip.get("name") for clip in old] == list(clips) and min(len(accessors), len(views)) > n:
        refs = {s[key] for clip in old for s in clip["samplers"] for key in ("input", "output")}
        ai, vi = len(accessors) - n, len(views) - n
        keep = {doc["skins"][0]["inverseBindMatrices"]}
        keep.update(
            i
            for mesh in doc["meshes"]
            for prim in mesh["primitives"]
            for i in (prim["indices"], *prim["attributes"].values())
        )
        if (
            refs == set(range(ai, len(accessors)))
            and max(keep) < ai
            and all(v.get("bufferView", -1) < vi for v in accessors[:ai] + doc.get("images", []))
            and [a.get("bufferView") for a in accessors[ai:]] == list(range(vi, len(views)))
            and all(v.get("byteOffset", 0) + v["byteLength"] <= views[vi]["byteOffset"] for v in views[:vi])
        ):
            payload = payload[: views[vi]["byteOffset"]]
            del accessors[ai:]
            del views[vi:]
    data = bytearray(payload)
    doc["animations"] = []

    def append(values, kind):
        if not np.isfinite(values).all():
            raise ValueError("동작에 잘못된 좌표가 있습니다.")
        accessor = dict(bufferView=len(views), componentType=5126, count=len(values), type=kind)
        if kind == "SCALAR":
            accessor.update(min=[0.0], max=[float(values[-1])])
        views.append(dict(buffer=0, byteOffset=len(data), byteLength=values.nbytes))
        data.extend(values.tobytes())
        accessors.append(accessor)
        return len(accessors) - 1

    for name, frames in clips.items():
        times = append(np.arange(len(frames), dtype="<f4") / 60, "SCALAR")
        samplers, channels = [], []
        for joint, channel, values in _clip_arrays(frames, rotations):
            output = append(values, "VEC3" if channel == "translation" else "VEC4")
            channels.append(dict(sampler=len(samplers), target=dict(node=joints[joint], path=channel)))
            samplers.append(dict(input=times, interpolation="LINEAR", output=output))
        doc["animations"].append(dict(name=name, channels=channels, samplers=samplers))
    doc["buffers"][0]["byteLength"] = len(data)
    meta = json.dumps(doc, allow_nan=False, ensure_ascii=False, separators=(",", ":")).encode()
    meta += b" " * (-len(meta) % 4)
    with path.open("wb") as stream:
        stream.write(struct.pack("<4sIII4s", b"glTF", 2, 28 + len(meta) + len(data), len(meta), b"JSON"))
        stream.write(meta)
        stream.write(struct.pack("<I4s", len(data), b"BIN\x00"))
        stream.write(data)
