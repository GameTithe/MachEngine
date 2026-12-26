"""CPU thumbnails from the active Mach AssetDB scene and cooked RGBA mipmaps."""
import io
import math
import re

from PIL import Image

from asset_library import atomic, digest, read_json

try:
    import numpy as np
except (ImportError, OSError):
    # Cached thumbnails remain available when using a different Python installation.
    np = None


SIZE = 512
MAX_FRAGMENTS = 24_000_000
DEFAULT_COLOR = [1, 1, 1, 1]


def _uint(index):
    if type(index) is not int or index < 0:
        raise ValueError("에셋 인덱스가 올바르지 않습니다.")
    return index


def _item(items, index):
    return items[_uint(index)]


def _parts(doc):
    """Match render_asset.cpp. Only roots of the default scene and their children render."""
    nodes, scenes = doc["nodes"], doc["scenes"]
    if len(nodes) > 65536:
        raise ValueError("미리보기 노드 수 제한을 초과했습니다.")
    children = [[] for _ in nodes]
    roots = []
    for i, node in enumerate(nodes):
        if "parent" in node:
            _item(children, node["parent"]).append(i)
        elif not scenes:
            roots.append(i)
    if scenes:
        roots = _item(scenes, doc.get("default_scene", 0))["roots"]
    if len(roots) > len(nodes):
        raise ValueError("장면 루트 수가 올바르지 않습니다.")
    visible, visited = [], set()
    pending = [(root, None) for root in roots]
    for index, parent in pending:
        node = _item(nodes, index)
        if index in visited:
            raise ValueError("장면에 중복되거나 순환하는 노드가 있습니다.")
        visited.add(index)
        visible.append((index, parent))
        pending.extend((child, index) for child in children[index])

    active = [(i, nodes[i]["mesh"]) for i, _ in visible if "mesh" in nodes[i]]
    if not nodes and not scenes:
        active = [(None, i) for i in range(len(doc["meshes"]))]
    parts, vertices, triangles = [], 0, 0
    for node, mesh in active:
        skin = nodes[node].get("skin") if node is not None else None
        for primitive in _item(doc["meshes"], mesh)["primitives"]:
            n, k = len(primitive["vertices"]), len(primitive["indices"])
            if not n or not k or k % 3:
                raise ValueError("삼각형 데이터가 비어 있거나 손상되었습니다.")
            vertices += n
            triangles += k // 3
            if vertices > 600_000 or triangles > 350_000 or len(parts) >= 2048:
                raise ValueError("미리보기용 메시 크기 제한을 초과했습니다.")
            parts.append((node, skin, primitive))
    if not parts:
        raise ValueError("기본 장면에 표시할 메시가 없습니다.")
    return visible, parts, triangles


def _values(data, shape):
    values = np.asarray(data)
    if values.shape != shape or values.dtype.kind not in "iuf" or not np.isfinite(values).all():
        raise ValueError("에셋 좌표 또는 색상 데이터가 손상되었습니다.")
    return values.astype(np.float32, copy=False)


def _indices(data, shape, count):
    values = np.asarray(data)
    if (values.shape != shape or values.dtype.kind not in "iu"
            or values.min() < 0 or values.max() >= count):
        raise ValueError("메시 또는 본 인덱스가 범위를 벗어났습니다.")
    return values.astype(np.int32, copy=False)


def _matrices(count, world, prim, skin, worlds):
    # Mach uses row vectors. Skinned positions already enter asset space through
    # the joint palette, so applying the mesh node again would move the bind pose.
    if skin is None:
        return world[None, :, :]
    bones = len(skin["joints"])
    if not 1 <= bones <= 128:
        raise ValueError("본 개수가 올바르지 않습니다.")
    joints = _indices(prim["skin"]["joints"], (count, 4), bones)
    weights = _values(prim["skin"]["weights"], (count, 4))
    if weights.min() < 0 or np.any(np.abs(weights.sum(axis=1) - 1) > 0.01):
        raise ValueError("스킨 가중치가 잘못되었습니다.")
    inverse = _values(skin["inverse_bind"], (bones, 4, 4))
    palette = inverse @ np.stack([worlds[_uint(i)] for i in skin["joints"]])
    result = np.zeros((count, 4, 4), dtype=np.float32)
    for slot in range(4):
        result += palette[joints[:, slot]] * weights[:, slot, None, None]
    return result


def _light(vertices, matrices, view):
    # Transform cooked smooth normals by the inverse transpose of the blended
    # linear transform. Cofactors avoid an inversion per skinned vertex.
    normal = _values([v["normal"] for v in vertices], (len(vertices), 3))
    a, b, c = matrices[:, :3, :3].transpose(1, 0, 2)
    first = np.cross(b, c)
    world = normal[:, :1]*first + normal[:, 1:2]*np.cross(c, a) + normal[:, 2:]*np.cross(a, b)
    world *= np.sign((first*a).sum(axis=1))[:, None]
    light = np.array([-0.37, -0.55, 0.75], dtype=np.float32) @ view
    diffuse = (world @ light) / np.maximum(np.linalg.norm(world, axis=1), 1e-9)
    return 0.57 + 0.46*np.clip(diffuse, 0, 1)


def _geometry(doc, visible, parts):
    worlds = {None: np.eye(4, dtype=np.float32)}
    for index, parent in visible:
        transform = _values(doc["nodes"][index]["local"], (4, 4))
        if not np.array_equal(transform[:, 3], [0, 0, 0, 1]):
            raise ValueError("노드의 변환 행렬이 잘못되었습니다.")
        worlds[index] = transform @ worlds[parent]
    # Mach faces +X with +Z up. From the front, screen-right points toward -Y.
    yaw, pitch = math.radians(23), math.radians(13)
    c, s = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    view = np.array([[-s, -c, 0], [c*sp, -s*sp, -cp], [c*cp, -s*cp, sp]], dtype=np.float32)
    result, bounds = [], []
    for node, skin, prim in parts:
        material = _item(doc["materials"], prim["material"])["common"]
        vertices, indices = prim["vertices"], prim["indices"]
        xyz = _values([v["position"] for v in vertices], (len(vertices), 3))
        faces = _indices(indices, (len(indices),), len(vertices)).reshape(-1, 3)
        bind = _item(doc["skins"], skin) if skin is not None else None
        matrices = _matrices(len(vertices), worlds[node], prim, bind, worlds)
        points = np.einsum("...i,...ij->...j", xyz, matrices[:, :3, :3]) + matrices[:, 3, :3]
        projected = points @ view.T
        used = projected[faces.ravel(), :2]
        bounds.extend((used.min(axis=0), used.max(axis=0)))
        result.append((projected, faces, vertices, material, _light(vertices, matrices, view)))
    lo, hi = np.min(bounds, axis=0), np.max(bounds, axis=0)
    extent = (hi - lo).max()
    if not np.isfinite(extent) or extent < 1e-7:
        raise ValueError("미리보기 대상의 크기가 잘못되었습니다.")
    center = (hi + lo) * 0.5
    for points, *_ in result:
        points[:, :2] -= center
        points *= SIZE * 0.88 / extent
        points[:, :2] += (SIZE - 1) * 0.5
    return result


def _pixels(doc, stream, index, cache):
    texture = _item(doc["textures"], index)
    if index in cache:
        return cache[index]
    if texture["format"] != "rgba8" or not 1 <= len(texture["mips"]) <= 15:
        raise ValueError("지원하지 않는 텍스처 형식입니다.")
    # Read one bounded mip per used base-color texture, never the full GPU payload.
    for mip in texture["mips"]:
        w, h = _uint(mip["width"]), _uint(mip["height"])
        if max(w, h) <= 1024:
            break
    size = _uint(mip["size"])
    if (not w or not h or max(w, h) > 2048 or size != w*h*4
            or size + sum(v.size for v in cache.values()) > 32*1024*1024):
        raise ValueError("텍스처 해상도 또는 크기가 잘못되었습니다.")
    stream.seek(_uint(mip["offset"]))
    data = stream.read(size)
    if len(data) != size:
        raise ValueError("텍스처 캐시가 잘렸습니다.")
    rgba = np.frombuffer(data, dtype=np.uint8).reshape(h, w, 4).astype(np.float32) / 255
    if texture["transfer"] == "srgb_rgb_linear_alpha":
        color = rgba[:, :, :3]
        color[:] = np.where(color <= 0.04045, color/12.92, ((color+0.055)/1.055)**2.4)
    elif texture["transfer"] != "linear":
        raise ValueError("지원하지 않는 텍스처 색 공간입니다.")
    cache[index] = rgba
    return rgba


def _wrap(coords, size, mode):
    if mode == 33071:
        return np.clip(coords, 0, size - 1)
    if mode == 10497:
        return coords % size
    if mode == 33648:
        folded = coords % (2 * size)
        return np.minimum(folded, 2 * size - 1 - folded)
    raise ValueError("지원하지 않는 텍스처 반복 방식입니다.")


def _sample(texels, uv, sampler):
    h, w = texels.shape[:2]
    pixel = uv * np.array([w, h], dtype=np.float32)
    if sampler["mag_filter"] == 9728:
        x, y = np.floor(pixel).astype(np.int64).T
        return texels[_wrap(y, h, sampler["wrap_t"]), _wrap(x, w, sampler["wrap_s"])]
    pixel -= 0.5
    origin = np.floor(pixel)
    x, y = origin.astype(np.int64).T
    u, v = (pixel - origin).T[:, :, None]
    x0, x1 = (_wrap(a, w, sampler["wrap_s"]) for a in (x, x+1))
    y0, y1 = (_wrap(a, h, sampler["wrap_t"]) for a in (y, y+1))
    top = texels[y0, x0] * (1-u) + texels[y0, x1] * u
    bottom = texels[y1, x0] * (1-u) + texels[y1, x1] * u
    return top * (1-v) + bottom * v


def _fragments(triangles, budget):
    # Expand triangle bounding boxes in batches, keeping temporary arrays bounded
    # even when a mesh has many overlapping triangles.
    a = triangles[:, 0]
    b, c = triangles[:, 1] - a, triangles[:, 2] - a
    area = b[:, 0]*c[:, 1] - b[:, 1]*c[:, 0]
    lo = np.clip(np.ceil(triangles[:, :, :2].min(axis=1)), 0, SIZE).astype(np.int32)
    hi = np.clip(np.floor(triangles[:, :, :2].max(axis=1)), -1, SIZE-1).astype(np.int32)
    widths = np.maximum(hi - lo + 1, 0)
    counts = widths[:, 0] * widths[:, 1]
    counts[np.abs(area) < 1e-6] = 0
    ends = np.cumsum(counts, dtype=np.int64)
    budget[0] -= int(ends[-1])
    if budget[0] < 0:
        raise ValueError("미리보기에서 겹치는 면이 너무 많습니다.")
    first = 0
    while first < len(counts):
        start = ends[first] - counts[first]
        last = np.searchsorted(ends, start + SIZE*SIZE, side="right")
        face = np.repeat(np.arange(first, last, dtype=np.int32), counts[first:last])
        first = last
        offset = (np.arange(len(face)) + start - (ends[face] - counts[face])).astype(np.int32)
        x = lo[face, 0] + offset % widths[face, 0]
        y = lo[face, 1] + offset // widths[face, 0]
        dx, dy = x.astype(np.float32) - a[face, 0], y.astype(np.float32) - a[face, 1]
        u = (dx * c[face, 1] - dy * c[face, 0]) / area[face]
        v = (dy * b[face, 0] - dx * b[face, 1]) / area[face]
        inside = (u >= -1e-5) & (v >= -1e-5) & (u+v <= 1.00001)
        if not inside.any():
            continue
        face, u, v = face[inside], u[inside], v[inside]
        ids = y[inside]*SIZE + x[inside]
        depth = a[face, 2] + u*b[face, 2] + v*c[face, 2]
        yield ids, depth, face, np.column_stack((1-u-v, u, v))


def _draw(doc, stream, visible, parts):
    image = np.zeros((SIZE*SIZE, 4), dtype=np.uint8)
    z = np.full(SIZE*SIZE, -np.inf, dtype=np.float32)
    textures, budget = {}, [MAX_FRAGMENTS]
    for points, faces, vertices, mat, shade in _geometry(doc, visible, parts):
        color = _values([v.get("color", DEFAULT_COLOR) for v in vertices], (len(vertices), 4))
        color *= _values(mat["base_color"], (4,))
        color[:, :3] *= shade[:, None]
        alpha = mat["alpha"]
        if alpha["mode"] not in ("OPAQUE", "MASK") or not 0 <= alpha["cutoff"] <= 1:
            raise ValueError("재질의 알파 형식이 잘못되었습니다.")
        binding = mat["textures"].get("base_color")
        if binding is not None:
            texels = _pixels(doc, stream, binding["texture"], textures)
            channel = str(_uint(binding["uv"]))
            uv = _values([v["uv"][channel] for v in vertices], (len(vertices), 2))
        for ids, depth, face, bary in _fragments(points[faces], budget):
            triangles = faces[face]
            sample = np.einsum("ij,ijk->ik", bary, color[triangles])
            if binding is not None:
                coords = np.einsum("ij,ijk->ik", bary, uv[triangles])
                sample *= _sample(texels, coords, binding["sampler"])
            if alpha["mode"] == "MASK":
                depth[sample[:, 3] < alpha["cutoff"]] = -np.inf
            np.maximum.at(z, ids, depth)
            keep = np.isfinite(depth) & (z[ids] == depth)
            rgb = np.clip(sample[keep, :3], 0, 1)
            srgb = np.where(rgb <= 0.0031308, rgb*12.92, 1.055*rgb**(1/2.4) - 0.055)
            image[ids[keep], :3] = np.rint(srgb * 255)
            image[ids[keep], 3] = 255
    if not image[:, 3].any():
        raise ValueError("미리보기에 표시할 면이 없습니다.")
    thumb = Image.fromarray(image.reshape(SIZE, SIZE, 4))
    output = io.BytesIO()
    thumb.resize((256, 256), Image.Resampling.LANCZOS).save(output, "PNG")
    return output.getvalue()


def _valid(path):
    if not path.is_file():
        return False
    try:
        with Image.open(path, formats=["PNG"]) as image:
            if image.size != (256, 256):
                return False
            image.verify()
        return True
    except (OSError, ValueError, SyntaxError, Image.DecompressionBombError):
        return False


def import_info(library, record, source):
    """Build the cache entry without changing the source or the cooked AssetDB."""
    key = record["key"]
    if not re.fullmatch("[a-f0-9]{64}", key):
        raise ValueError("에셋 키가 올바르지 않습니다.")
    folder = ".maha/assets/objects/" + key
    path = library.file(folder + "/asset.json")
    pixels = library.file(folder + "/textures.rgba")
    if path.stat().st_size > 128*1024*1024 or pixels.stat().st_size > 512*1024*1024:
        raise ValueError("에셋 메타데이터 또는 텍스처가 너무 큽니다.")
    for file, field in ((path, "asset_sha256"), (pixels, "pixels_sha256")):
        if field in record and digest(file) != record[field]:
            raise ValueError("에셋 캐시가 손상되었습니다. 에셋 패널에서 다시 가져오세요.")
    source_key = digest(source)
    target = library.store("thumbs/" + key + ".v2.png")
    try:
        doc = read_json(path)
        if source_key != doc["inputs"]["source_sha256"]:
            raise ValueError("원본이 변경되었습니다. 에셋 패널에서 다시 가져오세요.")
        visible, parts, triangles = _parts(doc)
        size = max((_uint(t["mips"][0]["width"]) for t in doc["textures"]), default=0)
        if not _valid(target):
            if np is None:
                raise ValueError("썸네일 생성에 NumPy가 필요합니다. tools/character/requirements.txt를 설치하세요.")
            with pixels.open("rb") as stream, np.errstate(over="raise", invalid="raise", divide="raise"):
                atomic(target, _draw(doc, stream, visible, parts))
    except (AttributeError, TypeError, IndexError, KeyError, ArithmeticError, RecursionError) as exc:
        raise ValueError("에셋 미리보기 데이터가 잘못되었습니다.") from exc
    if source.suffix.lower() == ".glb":
        model, cached_key = library.cache_source(source)
        if cached_key != source_key:
            raise ValueError("썸네일 생성 중 원본 모델이 변경되었습니다.")
    else:
        model = library.relative(source)
    rig = any(skin is not None for _, skin, _ in parts)
    return dict(model=model, sha256=source_key, thumbnail=library.relative(target), texture=size,
                category="character" if rig else "prop", rig=rig, triangles=triangles)
