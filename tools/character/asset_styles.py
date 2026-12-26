"""Project-local, versioned art direction. Snapshot the effective style with every attempt."""
from copy import deepcopy
from uuid import uuid4

from categories import art_prompt


def _preset(key, name, art, proportions, material, palette, detail):
    return dict(id=key, name=name, version=1, builtin=True, art=art, proportions=proportions,
                material=material, palette=palette, detail=detail, description="", images=[])


PRESETS = [
    _preset("toon", "Stylized Toon", "rounded shapes, crisp stylized toon colors", "4 heads tall",
            "matte painted", "warm saturated colors", "medium, readable silhouettes"),
    _preset("chibi", "Chibi", "cute simplified rounded toy forms", "3 heads tall",
            "soft matte vinyl", "pastel", "simple large accents"),
    _preset("anime", "Anime", "anime cel design, clean sculpted planes", "6 heads tall",
            "flat colors", "clear complementary colors", "fine graphic details"),
    _preset("low_poly", "Low Poly", "low-poly faceted geometric forms", "natural",
            "matte color blocks", "limited palette", "sparse"),
    _preset("painted", "Hand Painted", "hand painted brush textures", "stylized",
            "hand-painted surfaces", "earth tones", "expressive brush marks"),
    _preset("pbr", "Realistic PBR", "realistic proportions and physically plausible surfaces", "natural",
            "natural material albedo", "real-world colors", "fine material detail"),
    _preset("voxel", "Voxel", "voxel block construction, integer grid", "block proportions",
            "matte cube faces", "limited bold colors", "chunky pixel details"),
    _preset("custom", "Custom", "", "", "", "", ""),
]


def cleaned(value, limit, *, required=False):
    if not isinstance(value, str) or "\x00" in value or len(value) > limit or (required and not value.strip()):
        raise ValueError(f"텍스트 길이와 필수 입력을 확인하세요. 최대 {limit}자")
    return value.strip()


def lookup(items, key):
    for item in items:
        if item["id"] == key:
            return item
    raise ValueError("해당 항목이 없습니다. 목록을 새로고침하세요.")


def resolve_style(library, state, data):
    if not isinstance(data, dict):
        raise ValueError("스타일 설정이 필요합니다.")
    current = lookup(state["styles"], data.get("id") or state["active_style"])
    result = deepcopy(current)
    for field in ("name", "art", "proportions", "material", "palette", "detail", "description"):
        result[field] = cleaned(data.get(field, current[field]), 1600 if field == "description" else 160,
                                required=field == "name")
    images = data.get("images", current["images"])
    if not isinstance(images, list) or len(images) > 3:
        raise ValueError("스타일 참고 이미지는 최대 3장까지 지정할 수 있습니다.")
    result["images"] = [library.reference(path, picker="images" in data) for path in images if path]
    return result


def save_style(library, state, request):
    source = request["style"]
    style = resolve_style(library, state, source)
    if request.get("duplicate") or style["builtin"]:
        style.update(id=uuid4().hex, builtin=False, version=1)
        if any(s["name"] == style["name"] for s in state["styles"]):
            style["name"] = style["name"][:140] + " · " + style["id"][:5]
        state["styles"].append(style)
    else:
        if source.get("version") != style["version"]:
            raise ValueError("편집 중인 스타일의 새 버전이 있습니다. 다시 선택하세요.")
        style["version"] += 1
        lookup(state["styles"], style["id"]).update(style)
    library.write_record(f"styles/{style['id']}/{style['version']}.json", style)
    if request.get("activate", True):
        state["active_style"] = style["id"]
    return style


def styled_prompt(style, category, stage, description, part=None, reference=False, correction=""):
    directives = []
    for field in ("art", "proportions", "material", "palette", "detail", "description"):
        if field == "proportions" and category != "character":
            continue
        if style.get(field):
            directives.append(f"{field}: {style[field]}")
    style_text = "Project style: " + ". ".join(directives) if directives else ""
    context = []
    if reference:
        context.append("Image 1 describes the subject. Preserve its identity and proportions.")
    if style.get("images"):
        context.append(("The remaining images" if reference else "The attached images") +
                       " guide style and palette only. Do not copy their subjects or layouts.")
    context.extend((style_text, description))
    if correction:
        context.append("Correct this visible problem: " + correction)
    return art_prompt(category, stage, "\n".join(filter(None, context)), part)
