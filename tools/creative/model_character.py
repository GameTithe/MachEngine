"""One CPU recovery pass for high-quality, three-piece Pixal3D humanoids."""
import json
from pathlib import Path
import re
import struct


def affected(report):
    """A missing limb, a bad rig or a critical failure must never trigger this pass."""
    if report["category"] != "character" or report["eligible"] or report["critical"]:
        return ()
    parts = set()
    for issue in report["issues"]:
        if issue["code"] == "boundary":
            continue
        if issue["code"] != "detached" or issue.get("part") not in ("lower", "head"):
            return ()
        parts.add(issue["part"].title())
    if "Lower" in parts:
        # The old lower cut can split the thighs. Move both sides of that seam together.
        parts.add("Upper")
        # A fragmented head can lose a visor or other painted details in the same run.
        head = report.get("metrics", {}).get("meshes", {}).get("Head", {})
        if (any(i.get("part") == "head" for i in report["issues"]) and head.get("triangles")
                and head.get("debris_faces", 0) > head["triangles"] * .05):
            parts.add("Head")
    return tuple(sorted(parts))


def source_bytes(job, relative):
    if not isinstance(relative, str) or not re.fullmatch(r"[a-f0-9]{64}[/\\]source\.glb", relative):
        raise ValueError("원본 메시 경로를 확인하세요.")
    path = (job / relative).resolve(strict=True)
    if not path.is_relative_to(job) or not path.is_file():
        raise ValueError("원본 메시의 위치와 크기를 확인하세요.")
    from quality_glb import MAX_BYTES, preflight

    if path.stat().st_size > MAX_BYTES:
        raise ValueError("원본 메시의 위치와 크기를 확인하세요.")
    data = path.read_bytes()
    info = preflight(data, rig=False)
    if info["materials"] != 1 or info["textures"] != 2:
        raise ValueError("두 개의 PBR 맵을 가진 정적 Pixal3D 원본만 복구할 수 있습니다.")
    return data


def prepare(job: Path, folder: Path, parts):
    from pipeline import check_glb

    settings = json.loads((job / "build.json").read_bytes())
    cuts = settings.get("cuts")
    if (settings.get("category") != "character" or settings.get("quality") != "high"
            or settings.get("rig") is not True or not isinstance(settings.get("pieces"), dict)
            or sorted(settings["pieces"]) != ["head", "lower", "upper"]
            or not isinstance(cuts, list) or len(cuts) != 2 or any(type(n) not in (float, int) for n in cuts)
            or not .7 <= cuts[0] <= .94 or not .32 <= cuts[1] <= .64):
        raise ValueError("원본의 부위와 리깅 설정을 확인하세요.")
    doc = check_glb((job / "model.glb").read_bytes())
    joints = [doc["nodes"][i] for i in doc["skins"][0]["joints"]]
    if len(joints) != 16 or joints[0]["name"] != "Hips":
        raise ValueError("16관절 캐릭터의 기본 자세를 확인하세요.")
    shift = joints[0]["translation"][1] - cuts[1] * 1.8
    if not -.01 <= shift <= .01:
        raise ValueError("원본 리그의 바닥 오차가 큽니다.")
    (folder / "body.glb").write_bytes(source_bytes(job, settings["source"]))
    (folder / "upper.glb").write_bytes(source_bytes(job, settings["pieces"]["upper"]))
    (folder / "parts.json").write_text(json.dumps(dict(parts=parts, cuts=cuts, shift=shift)), encoding="utf-8")


def _streams(data):
    from pipeline import check_glb
    from quality_glb import preflight

    preflight(data, rig=True)
    doc = check_glb(data)
    # The Blender exporter emits one non-interleaved buffer view per accessor or image.
    # Restrict replacement to this exact layout, including the single inverse-bind stream.
    used = [a["bufferView"] for a in doc["accessors"]] + [i["bufferView"] for i in doc["images"]]
    if (doc.get("animations") or sorted(m["name"] for m in doc["meshes"]) != ["Head", "Lower", "Upper"]
            or any(len(m["primitives"]) != 1 for m in doc["meshes"])
            or sorted(used) != list(range(len(doc["bufferViews"])))):
        raise ValueError("지원하지 않는 캐릭터 메시 구성입니다.")
    start = 28 + struct.unpack_from("<I", data, 12)[0]
    views = []
    for view in doc["bufferViews"]:
        offset = start + view.get("byteOffset", 0)
        views.append(data[offset:offset + view["byteLength"]])
    return doc, views


def _part(doc, name):
    primitive = next(m for m in doc["meshes"] if m["name"] == name)["primitives"][0]
    streams = dict(indices=primitive["indices"], **primitive["attributes"])
    if set(streams) != {"indices", "POSITION", "NORMAL", "TEXCOORD_0", "JOINTS_0", "WEIGHTS_0"}:
        raise ValueError("캐릭터의 정점 속성을 확인하세요.")
    mat = doc["materials"][primitive["material"]]["pbrMetallicRoughness"]
    images = {k: doc["textures"][mat[k]["index"]]["source"]
              for k in ("baseColorTexture", "metallicRoughnessTexture")}
    return streams, images


def _pack(doc, views):
    payload = bytearray()
    for descriptor, data in zip(doc["bufferViews"], views, strict=True):
        payload.extend(b"\0" * (-len(payload) % 4))
        descriptor.update(byteOffset=len(payload), byteLength=len(data))
        payload.extend(data)
    doc["buffers"][0]["byteLength"] = len(payload)
    payload.extend(b"\0" * (-len(payload) % 4))
    header = json.dumps(doc, allow_nan=False, separators=(",", ":")).encode()
    header += b" " * (-len(header) % 4)
    return (struct.pack("<4sIII4s", b"glTF", 2, len(header) + len(payload) + 28, len(header), b"JSON")
            + header + struct.pack("<I4s", len(payload), b"BIN\0") + payload)


def restore(original, replacement, parts):
    """Keep the original scene, skeleton, inverse binds and untouched geometry byte-for-byte."""
    from quality_glb import preflight, same_bindings

    doc, views = _streams(original)
    donor, buffers = _streams(replacement)
    if (doc["skins"][0]["joints"] != donor["skins"][0]["joints"]
            or [(n.get("name"), n.get("children")) for n in doc["nodes"]]
            != [(n.get("name"), n.get("children")) for n in donor["nodes"]]):
        raise ValueError("복구 전후의 관절 순서가 일치하지 않습니다.")
    for part in parts:
        for field, target, source in zip(("accessors", "images"), _part(doc, part), _part(donor, part), strict=True):
            for key, index in target.items():
                src = donor[field][source[key]]
                dest = doc[field][index]["bufferView"]
                views[dest] = buffers[src["bufferView"]]
                doc["bufferViews"][dest] = dict(donor["bufferViews"][src["bufferView"]])
                doc[field][index] = dict(src, bufferView=dest)
    candidate = _pack(doc, views)
    preflight(candidate, rig=True)
    if not same_bindings(original, candidate):
        raise ValueError("복구 과정에서 캐릭터의 바인드 자세나 재질 연결이 변경됐습니다.")
    return candidate
