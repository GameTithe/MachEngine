"""MachEngine local 3D asset creation. GPU jobs belong to an external ComfyUI."""
import argparse
import base64
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import time

from PIL import Image, ImageFilter
import requests

from categories import CATEGORIES, PARTS, art_prompt
from pixal import EXPORT, VIEWS, graph


def write(path, data):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        tmp.write(data)
    Path(tmp.name).replace(path)


def save(path, info):
    write(path, json.dumps(info, indent=2, ensure_ascii=False).encode())


def check_glb(data):
    if len(data) < 20 or struct.unpack_from("<4sII", data) != (b"glTF", 2, len(data)):
        raise ValueError("Invalid or incomplete GLB")
    size, kind = struct.unpack_from("<I4s", data, 12)
    if kind != b"JSON":
        raise ValueError("Missing glTF document")
    document = json.loads(data[20:20+size])
    if not document.get("meshes"):
        raise ValueError("GLB has no mesh")
    return document


def verify_export(document, rig):
    primitives = [p for mesh in document["meshes"] for p in mesh["primitives"]]
    if not primitives:
        raise ValueError("No exported primitives")
    triangles = 0
    for primitive in primitives:
        count = document["accessors"][primitive["indices"]]["count"]
        if primitive.get("mode", 4) != 4 or count < 3 or count % 3:
            raise ValueError("Expected indexed triangles")
        triangles += count // 3
        if rig and not {"JOINTS_0", "WEIGHTS_0"}.issubset(primitive["attributes"]):
            raise ValueError("Mesh is missing skin weights")
    if rig:
        skins = document.get("skins", [])
        if len(skins) != 1 or not any(document["nodes"][j].get("name") == "Head"
                                      for j in skins[0]["joints"]):
            raise ValueError("Missing shared skeleton or Head joint")
        if any(n.get("skin") != 0 for n in document["nodes"] if "mesh" in n):
            raise ValueError("Unbound mesh")
    return triangles


def toon_settings(document):
    used = {p.get("material") for m in document["meshes"] for p in m["primitives"]}
    style = dict(bands=[0.02, 0.16], shadow_color=[0.12, 0.15, 0.19], outline_width=1.5)
    return {"schema_version": 1, "materials": [
        {"index": idx, "toon": style} for idx in sorted(used, key=lambda x: -1 if x is None else x)
    ]}


def artwork(args):
    """Explicit network operation, only the requested input is uploaded."""
    if args.output.exists():
        raise FileExistsError("Choose a new output to preserve the approved design")
    if args.provider == "codex":
        from codex_art import generate
        return write(args.output, generate(args.prompt, args.reference))
    fields = dict(prompt=args.prompt, model=args.model, size="1536x1024",
                  background="transparent", output_format="png")
    url = "https://api.openai.com/v1/images/"
    params = dict(headers={"Authorization": "Bearer " + os.environ["OPENAI_API_KEY"]},
                  timeout=(10, 600))
    if args.reference:
        with args.reference.open("rb") as stream:
            response = requests.post(url+"edits", data=fields,
                                     files={"image": stream}, **params)
    else:
        response = requests.post(url+"generations", json=fields, **params)
    response.raise_for_status()
    data = base64.b64decode(response.json()["data"][0]["b64_json"])
    Image.open(io.BytesIO(data)).verify()
    write(args.output, data)


def views(sheet, *, allow_wide=False):
    with Image.open(sheet) as source:
        w, h = source.size
        if w < h or w < 256 or h < 64:
            raise ValueError("Expected a horizontal four-view sheet")
        rgba = source.convert("RGBA")
    opaque = rgba.getchannel("A").getextrema()[0] == 255
    # Side views of a long asset can be much narrower than its front. Look for the
    # actual gutter before slicing so a strip from one view cannot bleed into the next.
    edges = [0]
    mask = rgba.getchannel("A").point(lambda a: int(a >= 100))
    occupied, _ = mask.getprojection()
    radius = w//10 if allow_wide else w//32
    for idx in range(1, 4):
        center = w*idx//4
        gap = center
        if not opaque:
            gap = min((x for x in range(center-radius, center+radius+1) if not occupied[x]),
                      key=lambda x: abs(x-center), default=center)
        edges.append(gap)
    edges.append(w)
    result = []
    for i, name in enumerate(VIEWS):
        frame = rgba.crop((edges[i], 0, edges[i+1], h))
        if not opaque:
            # Ignore transparent halos before ComfyUI fits the subject to its camera.
            alpha = frame.getchannel("A").point(lambda a: a if a >= 100 else 0)
            box = alpha.filter(ImageFilter.MedianFilter(5)).getbbox()
            # A long vehicle side can legitimately occupy much less than 1/4 of a row's height.
            wide = allow_wide and box and box[2]-box[0] >= frame.width/3 and box[3]-box[1] >= 8
            if not box or (not wide and box[3]-box[1] < h/4):
                raise ValueError(f"Empty or too small {name} view")
            frame.putalpha(alpha)
            frame = frame.crop(box)
        buf = io.BytesIO()
        frame.save(buf, "PNG")
        result.append(buf.getvalue())
    return result, opaque


def checked(response):
    if not response.ok:
        raise RuntimeError(f"ComfyUI {response.status_code}: {response.text[:2000]}")
    return response.json()


def server_has_job(base, prompt_id):
    # Query the queue first so a job completing during recovery is found in history.
    queue = checked(requests.get(base + "/queue", timeout=30))
    if any(entry[1] == prompt_id for key in ("queue_running", "queue_pending") for entry in queue[key]):
        return True
    return prompt_id in checked(requests.get(base + "/history/" + prompt_id, timeout=30))


def create_mesh(args, sheet, directory):
    frames, opaque = views(sheet, allow_wide=not CATEGORIES[args.category].humanoid)
    names = ["mach_" + hashlib.sha256(f).hexdigest()+".png" for f in frames]
    nodes = graph(names, args.seed, args.resolution, args.texture, remove_background=opaque)
    key = hashlib.sha256(json.dumps(nodes, sort_keys=True).encode()).hexdigest()
    job = directory/key
    job.mkdir(parents=True, exist_ok=True)
    raw = job/"source.glb"
    if raw.exists():
        check_glb(raw.read_bytes())
        return raw
    base = f"http://127.0.0.1:{args.port}/api"
    record = job/"queued.json"
    if args.retry and record.exists():
        if not getattr(args, "auto_runtime", False) or not server_has_job(
                base, json.loads(record.read_text())["prompt_id"]):
            record.unlink(missing_ok=True)
    if not record.exists():
        for name, data in zip(names, frames):
            reply = checked(requests.post(base+"/upload/image", timeout=60,
                            files={"image": (name, data, "image/png")}))
            if reply.get("name") != name:
                raise ValueError("Unexpected upload name")
        save(job/"workflow.json", nodes)
        prompt_id = checked(requests.post(base+"/prompt", json={"prompt": nodes},
                                         timeout=60))["prompt_id"]
        save(record, {"prompt_id": prompt_id})
    prompt_id = json.loads(record.read_text())["prompt_id"]
    print(f"Pixal3D {prompt_id}", flush=True)
    deadline = time.monotonic() + args.timeout
    while time.monotonic() < deadline:
        item = checked(requests.get(base+"/history/"+prompt_id, timeout=30)).get(prompt_id)
        if item:
            save(job/"history.json", item)
            if item["status"]["status_str"] != "success":
                record.unlink(missing_ok=True)
                raise RuntimeError(f"ComfyUI generation failed, inspect {job/'history.json'}")
            ref = item["outputs"][EXPORT]["3d"][0]
            reply = requests.get(base+"/view", params=ref, timeout=120)
            reply.raise_for_status()
            check_glb(reply.content)
            write(raw, reply.content)
            record.unlink(missing_ok=True)
            return raw
        time.sleep(2)
    raise TimeoutError(f"Job {prompt_id} pending, rerun to resume, see {record}")


STAGES = {
    "fast": (),
    "standard": ("head",),
    "high": ("head", "upper", "lower"),
    "ultra": ("head", "upper", "lower", "hands"),
}


def plan(args, job):
    from parts import split

    if not CATEGORIES[getattr(args, "category", "character")].humanoid:
        views(args.sheet, allow_wide=True)
        return "fast", None, {}
    mode = args.quality or ("standard" if args.head_sheet else "fast")
    sheets = {key: getattr(args, key+"_sheet") for key in PARTS}
    expected = list(STAGES[mode])
    if mode == "ultra" and sheets["hair"]:
        expected.append("hair")
    unused = [k for k, v in sheets.items() if v and k not in expected]
    unused.extend(k + "_seed" for k in PARTS
                  if k not in expected and getattr(args, k + "_seed", None) is not None)
    if unused:
        raise ValueError(f"{mode}: unused part inputs {unused}")
    if not expected:
        return mode, None, {}
    if mode == "ultra" and not sheets["hands"]:
        raise ValueError("Ultra requires an approved --hands-sheet. Use detail --part hands.")
    for path in filter(None, sheets.values()):
        views(path)
    directory = job/"sheets"
    outputs = {(directory/(k+".png")).resolve() for k in ("head", "upper", "lower")}
    if any(path.resolve() in outputs for path in filter(None, sheets.values())):
        raise ValueError("Store approved details outside the job's generated sheets folder")
    cuts = split(args.sheet, directory, args.cuts)
    return mode, cuts, {k: sheets[k] or directory/(k+".png") for k in expected}


def fragmented(path):
    # Closed Pixal surfaces normally have ~0.5 vertices per triangle before UV splits.
    # Excess UV islands signal a noisy reconstruction. This is a heuristic, not a
    # general glTF validity check. Apply it only to the local baked Pixal output.
    doc = check_glb(path.read_bytes())
    accessors = doc["accessors"]
    for mesh in doc["meshes"]:
        for p in mesh["primitives"]:
            if "TEXCOORD_0" not in p["attributes"] or "indices" not in p:
                continue
            triangles = accessors[p["indices"]]["count"] // 3
            vertices = accessors[p["attributes"]["POSITION"]]["count"]
            if triangles >= 10000 and vertices > triangles * 0.9:
                return True
    return False


def checked_piece(args, name, sheet, job):
    initial = getattr(args, name + "_seed", None)
    initial = args.seed if initial is None else initial
    for seed in (initial, (initial + 41) % (2**64)):
        options = argparse.Namespace(**vars(args))
        options.seed = seed
        path = create_mesh(options, sheet, job)
        if not fragmented(path):
            return path, seed
        print(f"Excess UV fragmentation on {name}, seed {seed}", flush=True)
    raise ValueError(f"Review {name} sheet before rebuilding. Previous model preserved.")


def make(args):
    job = args.job.resolve()
    job.mkdir(parents=True, exist_ok=True)
    try:
        mode, cuts, sheets = plan(args, job)
    except ValueError:
        # An invalid generated sheet cannot be reused on the next queue retry.
        if getattr(args, "auto_runtime", False) and args.sheet.resolve() == job / "sheet.png":
            args.sheet.rename(job / f"rejected-{time.time_ns()}.png")
        raise
    profile = CATEGORIES[args.category]
    base = "body" if profile.humanoid else args.category
    pieces, seeds = {}, {}
    for name, sheet in {base: args.sheet, **sheets}.items():
        print(f"Generating {name}", flush=True)
        pieces[name], seeds[name] = checked_piece(args, name, sheet, job)
        save(job/"progress.json", {k: str(v.relative_to(job)) for k, v in pieces.items()})
    source = pieces.pop(base)
    head = pieces.get("head")
    with tempfile.TemporaryDirectory(dir=job) as td:
        candidate = Path(td)/"model.glb"
        preview = Path(td)/"preview.png"
        cmd = [args.blender, "-b", "--factory-startup", "--disable-autoexec",
               "-t", "4", "--python-exit-code", "1", "-P",
               Path(__file__).with_name("blender_finish.py"), "--",
               "--input", source, "--output", candidate, "--preview", preview,
               "--triangles", str(args.triangles)]
        if not profile.humanoid:
            cmd.extend(["--static-size", str(profile.static_size), "--static-name", args.category.title()])
        if args.rig:
            cmd.append("--rig")
        if cuts:
            cmd.extend(["--cuts", *map(str, cuts)])
        for name, value in pieces.items():
            cmd.extend(["--"+name, value])
        subprocess.run(cmd, check=True, timeout=args.timeout)
        triangle_count = verify_export(check_glb(candidate.read_bytes()), args.rig)
        with Image.open(preview) as pic:
            pic.verify()
        preview.replace(job/"preview.png")
        candidate.replace(job/"model.glb")
    save(job/"build.json", dict(category=args.category, static_size=profile.static_size, source=str(source.relative_to(job)),
         head=str(head.relative_to(job)) if head else None, rig=args.rig,
         triangle_count=triangle_count, quality=mode, cuts=cuts, pieces={k: str(v.relative_to(job)) for k,v in pieces.items()},
         triangles=args.triangles, seed=args.seed, piece_seeds=seeds, texture=args.texture,
         resolution=args.resolution, model="Pixal3D Multiview INT8"))
    print(job/"model.glb", flush=True)


def publish(args):
    return publish_model(args.job/"model.glb", args.project, args.assetcook)


def publish_model(source, project, assetcook, *, receipt=False):
    data = source.read_bytes()
    document = check_glb(data)
    project = project.resolve(strict=True)
    settings = json.loads((project/"project.maha.json").read_text(encoding="utf-8-sig"))
    # Immutable source names keep the prior successful import usable on failure.
    key = hashlib.sha256(data).hexdigest()
    for attempt in range(1000):
        suffix = f"-restored-{attempt}" if attempt else ""
        dest = project/"assets"/"generated"/(key+suffix+".glb")
        if not dest.resolve().is_relative_to(project):
            raise ValueError("Invalid project asset path")
        if not dest.exists() or (dest.is_file() and dest.stat().st_size == len(data) and dest.read_bytes() == data):
            break
        # A user may have reimported an edited source under its original UUID.
        # Restoring a cached version must not overwrite the edited file.
        if not receipt:
            raise ValueError("Asset content differs")
    else:
        raise ValueError("No available restoration path")
    dest.parent.mkdir(parents=True, exist_ok=True)
    if not dest.exists():
        write(dest, data)
    if dest.read_bytes() != data:
        raise ValueError("Asset content differs")
    cmd = [assetcook, "cook", "--project", project,
           "--source", dest.relative_to(project).as_posix()]
    # Windows cache records use slash-separated paths even for native sources.
    # Preserve the registered UUID when cooking a previously published GLB.
    owners = []
    for record in (project/".maha"/"assets"/"records").glob("*.json"):
        info = json.loads(record.read_text(encoding="utf-8-sig"))
        if Path(info["source"]) == dest.relative_to(project):
            if record.stem != info["asset_id"]:
                raise ValueError("Corrupt asset record")
            owners.append(record.stem)
    if len(owners) > 1:
        raise ValueError("More than one asset owns this GLB")
    if owners:
        cmd.extend(["--id", owners[0]])
    if settings.get("bindings", {}).get("render.style") == "maha.render.toon":
        variants = dest.with_suffix(".variants.json")
        if not variants.exists():
            save(variants, toon_settings(document))
        cmd.extend(["--style", "toon", "--variants", variants.relative_to(project).as_posix()])
    if receipt:
        result = subprocess.run(cmd, capture_output=True, timeout=180,
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if result.returncode:
            raise RuntimeError("assetcook 등록 실패 · " + (result.stderr or result.stdout).decode("utf8", "replace")[-350:])
        return json.loads(result.stdout)["result"]
    subprocess.run(cmd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(required=True)
    for mode in ("concept", "turnaround", "detail"):
        image = sub.add_parser(mode)
        image.set_defaults(run=artwork, stage=mode)
        image.add_argument("--category", choices=CATEGORIES, default="character")
        image.add_argument("--provider", choices=("codex", "api"), default="codex")
        image.add_argument("--prompt", required=mode=="concept", default="")
        image.add_argument("--reference", type=Path, required=mode!="concept")
        image.add_argument("--output", type=Path, required=True)
        image.add_argument("--model", default="gpt-image-1.5")
        image.add_argument("--approve", action="store_true", required=mode!="concept")
        if mode == "detail":
            image.add_argument("--part", required=True, choices=PARTS)
    build = sub.add_parser("build")
    build.set_defaults(run=make)
    build.add_argument("--category", choices=CATEGORIES, default="character")
    build.add_argument("--auto-runtime", action="store_true")
    build.add_argument("--sheet", type=Path, required=True)
    for name in PARTS:
        build.add_argument("--"+name+"-sheet", type=Path)
        build.add_argument("--"+name+"-seed", type=int,
                           help="Regenerate this part without changing other cached meshes")
    build.add_argument("--quality", choices=STAGES)
    build.add_argument("--cuts", type=float, nargs=2, metavar=("NECK", "WAIST"))
    build.add_argument("--approve", action="store_true", required=True)
    build.add_argument("--job", type=Path, required=True)
    build.add_argument("--seed", type=int, default=42)
    build.add_argument("--resolution", type=int, default=1024)
    build.add_argument("--texture", type=int, default=1024)
    build.add_argument("--port", type=int, default=8197)
    build.add_argument("--timeout", type=int, default=3600)
    build.add_argument("--blender", default=os.environ.get("BLENDER","blender"))
    build.add_argument("--triangles", type=int)
    build.add_argument("--retry", action="store_true", help="Forget a stale prompt after a server reset")
    build.add_argument("--rig", action="store_true")
    cook = sub.add_parser("publish")
    cook.set_defaults(run=publish)
    cook.add_argument("--job", required=True, type=Path)
    cook.add_argument("--project", required=True, type=Path)
    cook.add_argument("--assetcook", default="assetcook")
    cook.add_argument("--approve", action="store_true", required=True)
    args = parser.parse_args()
    if args.run is artwork:
        if args.stage == "detail" and not CATEGORIES[args.category].humanoid:
            parser.error("부위 상세 생성은 인간형 캐릭터만 지원합니다.")
        args.prompt = art_prompt(args.category, args.stage, args.prompt, getattr(args, "part", None))
    if args.run is make:
        profile = CATEGORIES[args.category]
        if not profile.humanoid:
            custom = any(getattr(args, key + suffix) is not None
                         for key in PARTS for suffix in ("_sheet", "_seed"))
            if args.rig or args.cuts or custom or args.quality not in (None, "fast"):
                parser.error("정적 모델은 인체 분할·리깅 없이 단일 메시로 생성합니다.")
        if args.triangles is None:
            args.triangles = profile.triangles
        from contextlib import nullcontext
        from local_runtime import ensure_runtime, modeling_slot
        runtime = ensure_runtime() if args.auto_runtime else nullcontext(args.blender)
        with modeling_slot(), runtime as args.blender:
            args.run(args)
    else:
        args.run(args)


if __name__ == "__main__":
    main()
