"""MachMotionLab controls at the engine's 60 Hz tick rate.

The authoring axes are Blender +X left, -Y forward, +Z up. Wrist controls are
relative to the shoulder centre. Ankle controls are in character space.
"""

from math import cos, exp, log1p, pi, radians, sin, sqrt, tau

import numpy as np

ANKLE = 0.085


def _curve(times, keys):
    """Monotone cubic channels with stationary endpoints and no overshoot."""
    a = np.asarray(keys, float)
    x, y = a[:, 0], a[:, 1:]
    h = np.diff(x)[:, None]
    if (h <= 0).any():
        raise ValueError("Key times must increase")
    sec = np.diff(y, axis=0) / h
    m = np.zeros_like(y)
    l, r = sec[:-1], sec[1:]
    w1, w2 = 2 * h[1:] + h[:-1], h[1:] + 2 * h[:-1]
    np.divide((w1 + w2) * l * r, w1 * r + w2 * l, out=m[1:-1], where=(l * r > 0))
    t = np.clip(times, x[0], x[-1])
    i = np.searchsorted(x, t).clip(1, len(x) - 1) - 1
    u = (t - x[i])[:, None] / h[i]
    return (
        y[i]
        + (y[i + 1] - y[i]) * (u * u * (3 - 2 * u))
        + h[i] * (m[i] * u * (1 - u) ** 2 - m[i + 1] * u * u * (1 - u))
    ).tolist()


def _pose(root, hips, chest, head, left, right, width=0.13, yaw=7):
    return {
        "root": list(root),
        "hips": list(hips),
        "chest": list(chest),
        "head": list(head),
        "l_wrist": list(left),
        "r_wrist": list(right),
        "l_ankle": [width, 0.0, ANKLE],
        "r_ankle": [-width, 0.0, ANKLE],
        "l_foot": [yaw, 0.0, 0.0],
        "r_foot": [-yaw, 0.0, 0.0],
        "l_contact": True,
        "r_contact": True,
    }


def _idle(n, p):
    frames = []
    b = p["breath"]
    for i in range(n + 1):
        u = i * tau / n
        v = sin(u) + 0.1 * sin(2 * u - 0.2)
        # Exhale is longer than the rise. Hands lag the shoulder movement.
        z = 0.948 + b * 0.009 * v
        shift = 0.013 * b * cos(u - 0.4)
        reach = 0.022 * b * sin(u - 0.75)
        frames.append(
            _pose(
                [shift, 0.004 * b * v, z],
                [-2 + 0.9 * b * cos(u), 1, -28 * shift],
                [2 + 1.7 * b * cos(u + 0.3), 3 - 3.4 * b * v, 42 * shift],
                [2.4 * b * cos(u - 0.65), 0.8 + 1.8 * b * sin(u - 0.6), 0.9 * b * cos(u + 0.5)],
                [0.27 + reach * 0.4, -0.044 + reach, -0.549 + 0.005 * b * v],
                [-0.27 - reach * 0.5, -0.067 + reach * 0.7, -0.546 - 0.005 * b * v],
            )
        )
    return frames


def _fit_legs(f):
    # Evaluate hip offsets after the Z-X-Y rotation. Aim just inside the
    # two-bone reach sphere to keep the knees away from their singularities.
    yaw, pitch, roll = map(radians, f["hips"])
    caps = {}
    for side, d in (("l", 1), ("r", -1)):
        x = d * 0.097 * cos(roll) - 0.028 * sin(roll)
        z = -d * 0.097 * sin(roll) - 0.028 * cos(roll)
        y, z = -z * sin(pitch), z * cos(pitch)
        x, y = x * cos(yaw) - y * sin(yaw), x * sin(yaw) + y * cos(yaw)
        ankle = f[side + "_ankle"]
        dx = f["root"][0] + x - ankle[0]
        dy = f["root"][1] + y - ankle[1]
        caps[side] = ankle[2] - z + sqrt(0.85**2 - dx * dx - dy * dy)
    for side, cap in caps.items():
        if f[side + "_contact"]:
            f["root"][2] = min(f["root"][2], cap)
    for side, cap in caps.items():
        if not f[side + "_contact"]:
            extra = f["root"][2] - cap
            f[side + "_ankle"][2] += 0.008 * log1p(exp(extra / 0.008))


def _gait(n, p, running):
    stride, w = p["stride"] * (2.5 / 1.18 if running else 1), p["weight"]
    if running:
        stride = min(stride, 2.6)
    support = (0.292 + 0.038 * w) * (2 / max(2, stride)) ** 0.8 if running else (0.575 + 0.042 * w)
    # Anatomical left starts on the lead foot. During support the ankle moves
    # exactly one stride/cycle relative to the root, including double support.
    frames = []
    for i in range(n + 1):
        phase = i / n
        angle = phase * tau
        swing = cos(angle - 0.16)
        compression = 0.5 + 0.5 * cos(2 * (angle - (pi * support if running else 0.31)))
        roll = sin(angle - 0.17)
        yaw = (12 if running else 8) * swing
        tilt = (12 + 5 * w if running else 4 + 2 * w) + 2 * compression
        if running:
            z = 0.947 - (0.097 + 0.061 * w) * compression
        else:
            z = 0.947 - (0.061 + 0.037 * w + 0.12 * max(0.0, stride - 1.18)) * compression
        shift = (0.022 if running else 0.044) * sin(angle - 0.14)
        f = _pose(
            [shift, 0, z],
            [-yaw * 0.89, tilt * 0.22, -3 * roll],
            [yaw, tilt, 3.5 * roll],
            [-yaw * 0.11, tilt * 0.15, roll * 0.46],
            [0, 0, 0],
            [0, 0, 0],
        )
        for side, d in (("l", 1), ("r", -1)):
            u = (phase + (0 if d == 1 else 0.5)) % 1
            contact = u <= support
            y = stride * (u - 0.5 * support)
            pitch = lift = 0.0
            if not contact:
                s = (u - support) / (1 - support)
                # Cubic return leaves both contact boundaries at floor speed.
                y -= stride * s * s * (3 - 2 * s)
                b = sin(pi * s) ** 2
                if running:
                    lift = (0.30 - 0.055 * w) * b * (1 + 0.55 * cos(pi * s)) + 0.064 * sin(pi * s)
                    pitch = (42 - 5 * w) * sin(pi * s) * sin(pi * (s + 0.28))
                else:
                    lift = (0.123 - 0.024 * w) * b * (1 + 0.45 * cos(pi * s))
                    pitch = (19 - 4 * w) * sin(pi * s) * cos(pi * (s - 0.13))
                # Preserve sole clearance while the boot rotates around its ankle.
                a = radians(pitch)
                lift = max(lift, (0.20 if pitch > 0 else 0.064) * abs(sin(a)) - 0.077 * (1 - cos(a)))
            f[side + "_ankle"] = [d * (0.078 if running else 0.091), y, ANKLE + lift]
            f[side + "_foot"] = [d * (4 if running else 7), pitch, 0.0]
            f[side + "_contact"] = contact
            arm = d * cos(angle - 0.32)
            if running:
                # Bent elbows, cross-body forward drive, trailing knuckles low.
                reach = 0.385 - 0.064 * w
                wrist = [d * (0.225 + 0.123 * arm), -0.19 + reach * arm, -0.215 - 0.255 * arm]
            else:
                reach = (0.21 + 0.075 * (stride - 0.5)) * (1 - 0.15 * w)
                wrist = [
                    d * (0.265 + 0.014 * arm),
                    -0.062 + reach * arm,
                    -0.548 + 0.074 * arm**2 - 0.026 * arm,
                ]
            f[side + "_wrist"] = wrist
        _fit_legs(f)
        frames.append(f)
    return frames


def _rest(n, p):
    frames = _idle(n, p)
    if p["style"] == "sword":
        for i, frame in enumerate(frames):
            u = i * tau / n
            frame["r_wrist"] = [-0.36, -0.264 + 0.009 * cos(u) * p["breath"], -0.385]
            frame["blade"] = [-24, 56 + 2 * sin(u) * p["breath"], 14]
    return frames


def _attack(p):
    # At 60 Hz the default melee window is [6, 10); the motor still owns travel.
    rest = _rest(1, p)[0]
    w, reach = p["weight"], p["reach"]
    sword = p["style"] == "sword"
    t = np.arange(23)
    body = _curve(
        t,
        [
            # tick, lateral, retreat, pelvis height, hips yaw, chest yaw, lean, bend
            (0, *rest["root"], rest["hips"][0], rest["chest"][0], *rest["chest"][1:]),
            (3, -0.023, 0.04, 0.912 - 0.04 * w, -10, -25, 4, -5),
            (4, -0.042, 0.063, 0.89 - 0.046 * w, -14, -36, 6, -5),
            (6, -0.03, 0.015, 0.856 - 0.049 * w, 3, -15, 11, -3),
            (8, 0.028, -0.085, 0.883, 17, 26, 14 + 4 * w, 3),
            (10, 0.052, -0.093, 0.859, 23, 41, 15 + 4 * w, 6),
            (13, 0.034, -0.071, 0.855, 17, 29, 13, 4),
            (17, -0.01, 0.012, 0.902, -7, -8, 8, -2),
            (22, *rest["root"], rest["hips"][0], rest["chest"][0], *rest["chest"][1:]),
        ],
    )
    left = _curve(
        t,
        [
            (0, *rest["l_wrist"]),
            (4, 0.12, -0.41, -0.035),
            (8, 0.29, -0.08, -0.195),
            (11, 0.40, 0.035, -0.30),
            (17, 0.21, -0.245, -0.18),
            (22, *rest["l_wrist"]),
        ],
    )
    if sword:
        # Grip sweeps from the right shoulder across the centre, then brakes.
        # The blade is modelled along +Z and pivots about the palm, not the elbow.
        right = _curve(
            t,
            [
                (0, *rest["r_wrist"], *rest["blade"]),
                (3, -0.51, -0.096, 0.024, -72, 29, -7),
                (4, -0.535, -0.044, 0.151, -82, 22, -13),
                (6, -0.515, -0.255, 0.08, -56, 40, -12),
                (8, -0.125, -0.074 - reach, -0.085, 0, 88, 0),
                (10, 0.15, -0.423, -0.31, 47, 116, 16),
                (12, 0.175, -0.325, -0.305, 59, 121, 22),
                (15, -0.036, -0.357, -0.22, 33, 92, 35),
                (19, -0.392, -0.213, -0.415, -31, 57, 10),
                (22, *rest["r_wrist"], *rest["blade"]),
            ],
        )
    else:
        right = _curve(
            t,
            [
                (0, *rest["r_wrist"]),
                (3, -0.252, -0.16, 0.04),
                (4, -0.261, -0.055, -0.046),
                (6, -0.216, -0.302, 0.003),
                (8, -0.074, -0.076 - reach, 0.043),
                (9, -0.038, -0.091 - reach, 0.051),
                (11, -0.143, -0.382, 0.018),
                (15, -0.233, -0.187, 0.035),
                (22, *rest["r_wrist"]),
            ],
        )
    frames = []
    for (x, y, z, hy, cy, lean, bend), a, b in zip(body, left, right):
        f = _pose(
            [x, y, z],
            [hy, lean * 0.17, -bend * 0.28],
            [cy, lean, bend],
            [cy * 0.09, 2 + lean * 0.09, bend * 0.23],
            a,
            b[:3],
        )
        if sword:
            f["blade"] = b[3:]
        frames.append(f)
    frames[0] = rest
    frames[-1] = rest.copy()
    return frames


def _jump(p):
    # Only tuck and extend the limbs. The motor supplies the ballistic height.
    n = round(120 * sqrt(2 * p["jump_height"] / 9.81))
    frames = []
    for i in range(n + 1):
        u = i / n
        tuck = sin(pi * u) ** 2
        rise = sin(pi * u)
        f = _pose(
            [0, 0.035 * tuck, 0.95 - 0.037 * tuck],
            [0, 2 * tuck, 0],
            [4 * tuck, 4 + 8 * tuck, 0],
            [0, -5 * sin(tau * u), 0],
            [0.26 + 0.14 * tuck, -0.045 - 0.122 * rise, -0.54 + 0.73 * tuck],
            [-0.27 - 0.132 * tuck, -0.073 - 0.142 * rise, -0.55 + 0.724 * tuck],
        )
        for s, d in (("l", 1), ("r", -1)):
            lift = (0.133 + 0.07 * p["weight"] + 0.075 * d) * tuck
            f[s + "_ankle"] = [d * (0.129 + 0.022 * tuck), (0.082 - 0.181 * d) * tuck, ANKLE + lift]
            f[s + "_foot"] = [d * 7, (19 - 14 * d) * tuck, 0]
            f[s + "_contact"] = i in (0, n)
        if p["style"] == "sword":
            f["r_wrist"] = [-0.36 - 0.105 * rise, -0.256 - 0.03 * tuck, -0.385 + 0.375 * rise]
            f["blade"] = [-24 - 21 * tuck, 56 - 26 * tuck, 14]
        frames.append(f)
    return frames


def sample(clip, p, take=None):
    if clip == "idle":
        frames = _rest(round(p["idle_seconds"] * 60), p)
    elif clip == "attack":
        frames = _attack(p)
    elif clip == "jump":
        frames = _jump(p)
    else:
        running = clip == "run"
        n = round((30 if running else 64) / p["cadence"])
        frames = _gait(n, p, running)
        if p["style"] == "sword":
            for i, f in enumerate(frames):
                swing = cos(tau * i / n - 0.33)
                f["r_wrist"] = [-0.355 + 0.026 * swing, -0.225 - 0.161 * swing, -0.344 + 0.082 * swing]
                f["blade"] = [-21 - 2 * swing, 63 + 10 * swing, 13 - 3 * swing]
    if take is not None:
        from .capture import retarget

        frames = retarget(clip, frames, take)
    loop = clip in ("idle", "walk", "run")
    last = len(frames) - 1
    for i, f in enumerate(frames):
        changes = {}
        for edit in p["edits"]:
            if edit["clip"] != clip:
                continue
            dist = abs(i / last - edit["at"])
            if loop:
                dist = min(dist, 1 - dist)
            weight = max(0, 1 - dist / edit["radius"])
            channel = edit["channel"]
            changes.setdefault(channel, np.zeros(3))
            changes[channel] += np.array(edit["offset"]) * (weight**2 * (3 - 2 * weight))
        for channel, delta in changes.items():
            if abs(delta).max() > (0.12 if channel.endswith("wrist") else 25) + 1e-9:
                raise ValueError("겹치는 보정 키의 합이 관절 범위를 벗어납니다.")
            f[channel] = (np.array(f[channel]) + delta).tolist()
    if loop:
        frames[-1] = frames[0]
    return frames, loop
