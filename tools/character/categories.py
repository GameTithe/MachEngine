"""One category definition drives input guidance, reference art and mesh finishing."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Category:
    label: str
    hint: str
    direction: str
    triangles: int
    static_size: float | None = None  # Longest dimension in metres, before scene scaling.

    @property
    def humanoid(self):
        return self.static_size is None


CATEGORIES = {
    "character": Category(
        "인간형 캐릭터", "A포즈 · 양손 비움 · 부위별 생성과 리깅",
        "One humanoid game character. Show the full body from head to soles. Use a relaxed "
        "symmetrical A-pose, arms angled down and away from the torso, feet slightly apart "
        "and level. Both hands empty and visible, fingers relaxed and separated. No weapons, "
        "tools or props held, worn, floating or placed beside the character. Keep garments "
        "and distinguishing features. Leave clear gaps between arms, torso and legs.", 60000),
    "creature": Category(
        "동물·크리처", "자연스러운 기본 자세 · 정적 모델 · 최대 길이 1.5 m",
        "One animal or non-humanoid creature, complete from snout to tail. Use its natural "
        "balanced resting stance. Keep every limb readable, wings at rest and tail clear of "
        "the body. Preserve species-specific anatomy and markings. No rider or extra subjects.",
        45000, 1.5),
    "weapon": Category(
        "무기", "손잡이와 끝까지 한 모델 · 정적 모델 · 최대 길이 1 m",
        "One standalone game weapon. Show the entire silhouette, grip, guard and tip or muzzle. "
        "Keep the long axis vertical with the grip or stock down. Show the broad face first. "
        "No wielder, hands, scabbard, ammunition, action, pedestal or display rack.", 18000, 1.0),
    "prop": Category(
        "소품·아이템", "소품 하나 · 정적 모델 · 최대 길이 0.5 m",
        "One standalone game prop or collectible item in its normal upright orientation. "
        "Show its complete form including handles, fasteners and base. Keep it assembled. "
        "No holder, hands, person, packaging, stand, loose accessories or surrounding scene.",
        16000, 0.5),
    "environment": Category(
        "건축·환경", "독립된 환경 오브젝트 하나 · 정적 모델 · 최대 길이 4 m",
        "One freestanding environment asset or architectural module. Show all outer boundaries "
        "and a clean, level base suitable for placement. Preserve straight structural lines, "
        "openings and seams where relevant. No landscape, sky, terrain plane, people or "
        "neighboring structures.", 50000, 4.0),
    "vehicle": Category(
        "탈것", "탑승자 없는 완성체 · 정적 모델 · 최대 길이 4.5 m",
        "One complete unmanned vehicle at rest, upright with steering centered. Preserve its "
        "chassis, running gear and wheel or thruster count. Keep parts attached and access "
        "panels closed, lights off. No driver, road, scenery or motion trails.", 55000, 4.5),
}


COMMON = (
    "Production reference for a 3D game asset. Use flat, even neutral diffuse color. "
    "No lighting effects, glow, bloom, rim light, specular highlights, reflections, "
    "cast shadows or baked shadows. No visual effects, particles, aura, sparks, smoke, "
    "magic or motion blur. Transparent background with real alpha, no checkerboard, "
    "floor, labels, watermark or text. Keep the entire requested subject uncropped "
    "with clear margins. Apply these constraints even if the input shows otherwise."
)

FOUR_VIEWS = (
    "Create a landscape orthographic turnaround sheet. EXACTLY four equally spaced views of "
    "the same subject in one horizontal row. Center each within its own quarter at x=12.5%, "
    "37.5%, 62.5%, 87.5%. In order: front, strict side profile facing viewer left, back, "
    "strict side profile facing viewer right. Identical scale, pose, colors and features. "
    "Align bottom edges. Leave a transparent gutter between views, no dividers or frames. "
    "Match the reference design and proportions."
)

PARTS = {
    "head": "Only the head including face and headwear. Preserve every marking. End at the chin.",
    "upper": "Only the upper body from neckline to belt, both arms in A-pose, empty hands, fingers visible.",
    "lower": "Only the lower body from belt to soles, feet slightly apart, including trousers and footwear.",
    "hands": "One empty hand or glove only, wrist on top, fingers separated pointing down, for mirroring.",
    "hair": "Only the hairstyle as a removable hair piece fitting the head, no face or skin.",
}


def art_prompt(category, stage, description="", part=None):
    profile = CATEGORIES[category]
    if stage == "detail":
        if not profile.humanoid or part not in PARTS:
            raise ValueError("부위 상세 생성은 인간형 캐릭터만 지원합니다.")
        # Full-body instructions would cause a second character to appear beside the detail.
        subject = "Isolate the requested character part, no props or weapons. " + PARTS[part]
    else:
        subject = profile.direction
    if stage == "concept":
        layout = ("One centered view only. When a reference is supplied, adapt its design to "
                  "the requested asset and changes while retaining its identity.")
    elif stage in ("turnaround", "detail"):
        layout = FOUR_VIEWS + " Landscape 2:1."
    else:
        raise ValueError("Unknown image stage")
    return "\n".join(filter(None, (description.strip(), COMMON, subject, layout)))
