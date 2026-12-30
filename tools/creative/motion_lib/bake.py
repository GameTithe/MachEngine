"""Private Blender entry point. Only accepts the provider's staging directory."""

import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from motion_lib import controls, ik, pack, weights


def bake(work):
    spec = json.loads((work / "settings.json").read_text(encoding="utf-8"))
    base = work / "rig.glb"
    authored = not base.exists()
    if authored:
        from motion_lib import atlas

        atlas.build(base, spec.get("_palette", {}))
    doc, payload = pack.read(base)
    joints, rest, rotations, directions = pack.bind(doc, payload)
    payload, repaired = weights.repair(doc, payload, rest, joints)
    soles = pack.soles(doc, payload, joints, rest)
    clips, reports = {}, {}
    for i, name in enumerate(("attack", "idle", "walk", "run", "jump")):
        take = json.loads((work / "take.json").read_bytes()) if name == spec.get("_slot") else None
        frames, loop = controls.sample(name, spec, take)
        driver = ik.Driver(rest, directions, soles)
        solved = [driver.solve(frame) for frame in frames]
        if loop and solved[0] != solved[-1]:
            raise ValueError("반복 동작의 시작점과 끝점이 다릅니다.")
        report = driver.diagnostics(solved)
        report.update(index=i, ticks=len(frames) - 1, loop=loop)
        if name == "attack":
            report["impact_tick"] = 8
        if take:
            report.update(take_frames=len(take["joints"]), take_fps=take["fps"])
        elif name in ("walk", "run"):
            stride = spec["stride"]
            if name == "run":
                stride = min(stride * 2.5 / 1.18, 2.6)
            report["stride_m"] = stride * driver.leg_scale
        reports[name] = report
        clips[name] = solved
    pack.write(work / "model.glb", doc, payload, joints, rotations, clips)
    # Local blade extends along +Z. Convert the centre of the palm to Maha's
    # +X forward, +Y right, +Z up authoring coordinates.
    palm = rest["Hand.R"] + directions["Hand.R"] * (0.073 * driver.arm_scale)
    metrics = dict(
        rig="atlas16" if authored else "registered",
        bytes=(work / "model.glb").stat().st_size,
        triangles=sum(
            doc["accessors"][p["indices"]]["count"] // 3 for m in doc["meshes"] for p in m["primitives"]
        ),
        skin=0,
        tick_rate=60,
        corrected_lower_vertices=repaired,
        hand_joint=list(joints).index("Hand.R"),
        grip=[-palm.y, -palm.x, palm.z],
        clips=reports,
    )
    (work / "motion.json").write_text(
        json.dumps(dict(settings=spec, metrics=metrics), indent=2, allow_nan=False), encoding="utf-8"
    )


if __name__ == "__main__":
    staging = Path(sys.argv[sys.argv.index("--") + 1])
    try:
        bake(staging)
    except (KeyError, IndexError, TypeError, ValueError, OverflowError) as exc:
        message = str(exc) if isinstance(exc, ValueError) else "캐릭터의 16관절 GLB 형식을 확인하세요."
        (staging / "error.txt").write_text(message[:300], encoding="utf-8")
        raise
