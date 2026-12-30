"""Convert evaluated MotionLab pivots back to proportion-neutral IK controls."""

import math
from copy import deepcopy

import numpy as np

from .controls import ANKLE


def _angles(side, up):
    # Invert the solver's Z-X-Y rotation order. Do not infer a full spin from
    # two near-coincident markers in a motion capture frame.
    y = np.cross(up, side)
    if np.linalg.norm(y) < 1e-5:
        raise ValueError("몸통 방향을 확인할 수 없는 동작입니다.")
    z = up / np.linalg.norm(up)
    y /= np.linalg.norm(y)
    x = np.cross(y, z)
    angles = np.degrees([math.atan2(-y[0], y[1]), math.asin(np.clip(y[2], -1, 1)), math.atan2(-x[2], z[2])])
    angles = np.clip(angles, [-85, -70, -60], [85, 70, 60])
    yaw, pitch, roll = np.radians(angles)
    sx, sy, sz = np.cos(roll), np.sin(pitch) * np.sin(roll), -np.cos(pitch) * np.sin(roll)
    # Anchor the wrists to the *limited* torso so a turn doesn't pull them away.
    side = np.array([sx * np.cos(yaw) - sy * np.sin(yaw), sx * np.sin(yaw) + sy * np.cos(yaw), sz])
    return angles.tolist(), side


def _mix(a, b, t):
    w = t * t * (3 - 2 * t)
    return {
        key: (a[key] if w < 0.5 else b[key])
        if key.endswith("_contact")
        else (np.asarray(a[key]) * (1 - w) + np.asarray(b[key]) * w).tolist()
        for key in a
    }


def retarget(clip, reference, take):
    data = np.asarray(take["joints"], dtype=float)
    names = take["names"]
    last = len(data) - 1
    n = len(reference) - 1
    loop = clip in ("walk", "run", "idle")
    if loop:
        n = max(3, round(last * 60 / take["fps"]))
    if clip == "attack":
        source_event = take.get("events", {}).get("impact")
        if source_event is None:
            reach = data[:, names.index("r_wrist")] - data[:, names.index("r_shoulder")]
            source_event = 1 + int(np.argmax(np.linalg.norm(reach[1:-1], axis=1)))
        times = np.interp(np.arange(n + 1), [0, 8, n], [0, source_event, last])
    else:
        times = np.linspace(0, last, n + 1)
    # Remove horizontal root travel while retaining local weight shifts.
    root = data[:, names.index("pelvis"), :2]
    radius = max(1, min(last // 2, round(take["fps"] * 0.25)))
    window = np.ones(2 * radius + 1) / (2 * radius + 1)
    smooth = [np.convolve(np.pad(column, radius, mode="edge"), window, "valid") for column in root.T]
    sway = np.clip(root - np.stack(smooth, axis=1), -0.18, 0.18)
    frames = []
    for index, t in enumerate(times):
        source = min(last - 1, int(t))
        k = t - source
        row = dict(zip(names, data[source] * (1 - k) + data[source + 1] * k))
        hips = row["l_hip"] - row["r_hip"]
        shoulders = row["l_shoulder"] - row["r_shoulder"]
        angles, side_vector = _angles(shoulders, row["neck"] - row["spine"])
        f = deepcopy(reference[round(index * (len(reference) - 1) / n)])
        f["chest"] = angles
        f["hips"], _ = _angles(hips, row["spine"] - row["pelvis"])
        f["head"], _ = _angles(shoulders, row["head"] - row["neck"])
        # Monocular tracking often foreshortens just the farther arm or leg.
        # Measure both sides independently before fitting the target skeleton.
        lengths = {}
        for s in ("l_", "r_"):
            leg = np.linalg.norm(row[s + "hip"] - row[s + "knee"]) + np.linalg.norm(
                row[s + "knee"] - row[s + "ankle"]
            )
            arm = np.linalg.norm(row[s + "shoulder"] - row[s + "elbow"]) + np.linalg.norm(
                row[s + "elbow"] - row[s + "wrist"]
            )
            if not 0.25 < leg < 1.4 or not 0.18 < arm < 1.1:
                raise ValueError("모션의 팔·다리 길이가 지원 범위를 벗어납니다.")
            lengths[s[0]] = leg, arm
        origin = row["pelvis"]
        # The actual leap belongs to the motor. Keep knee tuck and pelvic recoil.
        height = (
            0.97
            + sum((row[s + "_hip"][2] - leg - 0.085) * 0.857 / leg for s, (leg, _) in lengths.items()) / 2
        )
        x, y = sway[source] * (1 - k) + sway[source + 1] * k
        f["root"] = [x, y, np.clip(height, 0.35, 0.97)]
        for foot, side, d in ((0, "l", 1), (1, "r", -1)):
            leg, arm = lengths[side]
            scale = 0.857 / leg
            arm_delta = row[side + "_wrist"] - row[side + "_shoulder"]
            f[side + "_wrist"] = (arm_delta * (0.581 / arm) + side_vector * (d * 0.188)).tolist()
            ankle = row[side + "_ankle"]
            target = (ankle - origin) * scale + f["root"]
            target[0] -= (row[side + "_hip"][0] - origin[0]) * scale - d * 0.097
            contact = take["contacts"][round(t)][foot] >= 0.5
            target[2] = ANKLE if contact else max(ANKLE, target[2])
            f[side + "_ankle"] = target.tolist()
            f[side + "_contact"] = contact
            toe = row[side + "_toe"] - ankle
            yaw = math.degrees(math.atan2(toe[0], -toe[1]))
            tilt = math.degrees(math.atan2(-toe[2], math.hypot(*toe[:2]))) - 12.8
            f[side + "_foot"] = [np.clip(yaw, -55, 55), np.clip(tilt, -25, 45), 0]
        frames.append(f)
    # Blend *controls* before solving IK, keeping joint lengths and contacts.
    if loop:
        count = max(1, min(round(n * 0.18), 24))
        for i in range(1, count + 1):
            frames[n - count + i] = _mix(frames[n - count + i], frames[0], i / count)
    else:
        for i in range(3):
            frames[i] = _mix(reference[i], frames[i], i / 3)
            frames[-1 - i] = _mix(reference[-1 - i], frames[-1 - i], i / 3)
    return frames
