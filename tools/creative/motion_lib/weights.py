"""Repair the original split Mach High rig only when a belt follows the hand."""

import numpy as np

from . import pack


def _ramp(low, high, x):
    t = np.clip((x - low) / (high - low), 0, 1)
    return t * t * (3 - 2 * t)


def _weights(name, xyz, rest, joints):
    x, z = xyz[:, 0], xyz[:, 1]
    side = _ramp(-0.045, 0.045, x)
    x = np.abs(x)
    weights = {}
    hip, neck = rest["Hips"].z, rest["Neck"].z
    if name == "Upper":
        # At belt height, only the outboard sleeve and hand should follow the arm.
        threshold = np.quantile(x, 0.995) * 0.58 - 0.23 * (z - (hip + 0.1))
        elbow, hand = rest["Forearm.L"], rest["Hand.L"]
        arm = _ramp(threshold - 0.05, threshold + 0.05, x) * _ramp(-0.065, 0.065, neck - z)
        wrist = _ramp(0.0, 0.15, (x - hand.x) * 0.55 + (hand.z - z) * 0.65 + 0.065)
        fore = _ramp(-0.11, 0.11, (x - elbow.x) * 0.75 + (elbow.z - z) * 0.65)
        collar = _ramp(neck - 0.01, neck + 0.1, z)
        spine = _ramp(hip - 0.015, hip + 0.18, z)
        weights["Hips"] = (1 - arm) * (1 - collar) * (1 - spine)
        weights["Spine"] = (1 - arm) * (1 - collar) * spine
        weights["Head"] = (1 - arm) * collar
        for sf, factor in ((".L", side), (".R", 1 - side)):
            weights["UpperArm" + sf] = factor * arm * (1 - fore)
            weights["Forearm" + sf] = factor * arm * fore * (1 - wrist)
            weights["Hand" + sf] = factor * arm * fore * wrist
    else:
        knee, ankle = rest["Shin.L"].z, rest["Foot.L"].z
        pelvis = _ramp(hip - 0.17, hip - 0.025, z)
        thigh = _ramp(knee - 0.075, knee + 0.075, z)
        boot = 1 - _ramp(ankle + 0.035, ankle + 0.115, z)
        weights["Hips"] = pelvis
        for sf, factor in ((".L", side), (".R", 1 - side)):
            weights["Thigh" + sf] = factor * (1 - pelvis) * thigh
            weights["Shin" + sf] = factor * (1 - pelvis) * (1 - thigh) * (1 - boot)
            weights["Foot" + sf] = factor * (1 - pelvis) * (1 - thigh) * boot
    matrix = np.column_stack(list(weights.values()))
    order = np.argsort(-matrix, axis=1)[:, :4]
    names = np.array([list(joints).index(key) for key in weights], dtype=np.uint8)
    selected = np.take_along_axis(matrix, order, axis=1)
    return names[order], (selected / selected.sum(axis=1)[:, None]).astype("<f4")


def repair(doc, payload, rest, joints):
    meshes = {m.get("name"): m["primitives"] for m in doc["meshes"]}
    if (
        set(meshes) != {"Head", "Upper", "Lower"}
        or doc["skins"][0].get("name") != "Humanoid"
        or any(len(prims) != 1 for prims in meshes.values())
    ):
        return payload, 0
    lower = meshes["Lower"][0]["attributes"]
    groups = pack.array(doc, payload, lower["JOINTS_0"], "VEC4")
    values = pack.array(doc, payload, lower["WEIGHTS_0"], "VEC4")
    hand = [i for i, k in enumerate(joints) if k.startswith(("Forearm.", "Hand."))]
    misplaced = int(np.count_nonzero((np.isin(groups, hand) & (values > 0.15)).any(axis=1)))
    if misplaced < max(10, 0.005 * len(groups)):
        return payload, 0
    data = bytearray(payload)
    for name in ("Lower", "Upper"):
        attrs = meshes[name][0]["attributes"]
        xyz = pack.array(doc, payload, attrs["POSITION"], "VEC3")
        if len(xyz) > 500_000:
            raise ValueError("리그 보정에 필요한 정점 수를 초과했습니다.")
        indices, weights = _weights(name, xyz, rest, joints)
        for key, component, buffer in (("JOINTS_0", 5121, indices), ("WEIGHTS_0", 5126, weights)):
            # Original views may be interleaved with UVs or normals. Append only
            # the replacements; no source view or texture is mutated in-place.
            attrs[key] = len(doc["accessors"])
            doc["accessors"].append(
                dict(
                    type="VEC4", componentType=component, count=len(xyz), bufferView=len(doc["bufferViews"])
                )
            )
            doc["bufferViews"].append(
                dict(buffer=0, byteOffset=len(data), byteLength=buffer.nbytes, target=34962)
            )
            data.extend(buffer.tobytes())
    return data, misplaced
