"""Bound the work before starting Blender, GPU inference or an additional ChatGPT turn."""
import math
import re

from . import fx, model, motion

ARENA = "74000000-0000-4000-8000-000000000001"
UUID = re.compile(r"^[\da-f]{8}-(?:[\da-f]{4}-){3}[\da-f]{12}$", re.ASCII)
PALETTE = ("primary", "secondary", "accent")
TRIGGERS = ("slash", "attack_started", "hit", "death", "startup")


def check(condition, message):
    if not condition:
        raise ValueError(message)


def asset_id(value):
    return isinstance(value, str) and UUID.fullmatch(value) is not None


def _model(spec, slot):
    if slot != "prop" and (spec is None or asset_id(spec)):
        return spec
    check(isinstance(spec, dict), "모델의 제작 방법을 지정하세요.")
    if slot == "avatar" and spec.get("method") == "atlas":
        check(set(spec) <= {"method", *PALETTE} and all(
            isinstance(value, str) and re.fullmatch("#[0-9a-fA-F]{6}", value)
            for k, value in spec.items() if k != "method"), "Atlas의 색상을 확인하세요.")
        return dict(spec)
    item = model.validate(spec)
    if slot != "prop":
        check(item["category"] == ("weapon" if slot == "weapon" else "character"),
              "캐릭터 또는 무기 슬롯과 모델 종류가 일치하지 않습니다.")
    return item


def _prop(spec):
    check(isinstance(spec, dict) and set(spec) == {"name", "translation", "model", "replace"},
          "배치할 모델과 이름, 위치, 교체 대상을 확인하세요.")
    check(spec["replace"] is None or asset_id(spec["replace"]), "교체 대상 ID를 확인하세요.")
    name = spec["name"]
    check(isinstance(name, str) and 0 < len(name.strip()) <= 80 and not re.search(r"[\0-\x1f]", name),
          "배치할 모델의 이름을 확인하세요.")
    xyz = spec["translation"]
    check(isinstance(xyz, list) and len(xyz) == 3 and
          all(type(n) in (float, int) and math.isfinite(n) and abs(n) <= 10000 for n in xyz),
          "배치 좌표를 확인하세요.")
    return dict(spec, model=_model(spec["model"], "prop"))


def _effect(spec):
    check(isinstance(spec, dict) and spec.get("trigger") in TRIGGERS, "이펙트 발동 조건을 지정하세요.")
    if spec.get("style") == "remove":
        check(set(spec) == {"trigger", "style"}, "해제할 이펙트의 발동 조건만 지정하세요.")
        return spec
    # The offline authoring tool knows attack_started. Luau controls the separate slash slot.
    trigger = spec["trigger"]
    options = {k: v for k, v in spec.items() if k not in ("arc", "tilt", "prompt", "offset") or v is not None}
    if trigger == "slash":
        options["trigger"] = "attack_started"
    return dict(fx.validate(options), trigger=trigger)


def validate(command):
    fields = {"avatar", "weapon", "props", "motion", "effects", "allow_art"}
    check(isinstance(command, dict) and set(command) == fields and type(command["allow_art"]) is bool,
          "지원하는 제작 항목만 지정하세요.")
    check(isinstance(command["props"], list) and len(command["props"]) <= 4, "배치할 모델은 최대 4개입니다.")
    check(isinstance(command["effects"], list) and len(command["effects"]) <= 5,
          "이펙트는 발동 조건마다 하나씩 지정하세요.")
    avatar, weapon = (_model(command[k], k) for k in ("avatar", "weapon"))
    props = [_prop(p) for p in command["props"]]
    targets = [p["replace"] for p in props if p["replace"]]
    check(len(set(targets)) == len(targets), "같은 대상을 두 번 교체할 수 없습니다.")
    effects = [_effect(e) for e in command["effects"]]
    check(len({e["trigger"] for e in effects}) == len(effects), "같은 조건의 이펙트는 하나만 지정하세요.")
    controls = command["motion"]
    if controls is not None:
        check(isinstance(controls, dict) and all(not k.startswith("_") for k in controls),
              "등록된 모델만 모션에 사용할 수 있습니다.")
        take = controls.get("take")
        controls = motion.validate({k: v for k, v in controls.items() if k != "take"})
        if take is not None:
            check(isinstance(take, dict) and set(take) == {"sha256", "slot"}
                  and isinstance(take["sha256"], str) and re.fullmatch("[0-9a-f]{64}", take["sha256"])
                  and take["slot"] in motion.CLIPS, "캡처 해시와 동작 슬롯을 확인하세요.")
            controls["take"] = take
    if isinstance(avatar, dict) and avatar["method"] == "atlas" and controls is None:
        controls = motion.validate({})
    check(avatar or weapon or props or effects or controls, "제작할 모델, 동작 또는 이펙트를 지정하세요.")
    models = [avatar, weapon, *(p["model"] for p in props)]
    remote = sum(isinstance(m, dict) and m["method"] == "pixal" for m in models)
    remote += sum(e["style"] == "custom" for e in effects)
    check(not remote or command["allow_art"], "원화·맞춤 이펙트 제작에 추가 ChatGPT 사용을 허용하거나 로컬 방식을 선택하세요.")
    return dict(avatar=avatar, weapon=weapon, props=props, effects=effects, motion=controls)
