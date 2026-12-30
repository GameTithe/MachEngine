"""MotionLab's analytic two-bone solver, scaled around each character's hips."""

import math

import numpy as np
from mathutils import Quaternion
from mathutils import Vector as V

X, F, Z = V((1, 0, 0)), V((0, -1, 0)), V((0, 0, 1))
SIDES = (("l", ".L", 1), ("r", ".R", -1))
LEG = math.hypot(0.435, 0.009) + math.hypot(0.422, 0.002)
ARM = math.hypot(0.215, 0.228) + math.hypot(0.184, 0.194)


def unit(vec, fallback=Z):
    return vec.normalized() if vec.length > 1e-6 else fallback.copy()


def swing(parent, rest, direction):
    source = parent @ unit(rest)
    return (source.rotation_difference(unit(direction, source)) @ parent).normalized()


def bend(base, goal, pole, a, b, fallback):
    """Analytic two-bone IK. Project unreachable goals onto the reachable shell."""
    diff = goal - base
    axis = unit(diff, -Z)
    dist = min(a + b - 1e-5, max(abs(a - b) + 1e-5, diff.length))
    side = pole - base
    side -= axis * side.dot(axis)
    hint = fallback - axis * fallback.dot(axis)
    if side.length < 0.025:
        side += unit(hint, axis.orthogonal().normalized()) * (0.025 - side.length)
    u = (dist * dist + a * a - b * b) / (2 * dist)
    middle = base + axis * u + unit(side, axis.orthogonal().normalized()) * math.sqrt(max(0, a * a - u * u))
    return middle, base + axis * dist, max(0, diff.length - dist)


def rotation(deg):
    yaw, pitch, roll = map(math.radians, deg)
    return Quaternion(Z, yaw) @ Quaternion(X, pitch) @ Quaternion((0, 1, 0), roll)


def sword_hand(angles, hand_axis, forearm):
    # In bind pose the weapon's +Z is rotated onto Maha +Y (Blender -X).
    # Keep the blade on its arc while rolling the palm toward the forearm.
    # The positive denominator avoids a wrist flip as the two become parallel.
    yaw, pitch, twist = map(math.radians, angles)
    blade = -X
    palm = unit(hand_axis - blade * hand_axis.dot(blade), -Z)
    base = Quaternion(Z, yaw) @ Quaternion(X, pitch) @ Quaternion((0, 1, 0), math.pi / 2)
    target = base.inverted() @ forearm
    roll = math.radians(150) + twist * 0.25
    guide = Quaternion(blade, roll) @ palm
    roll += math.atan2(target.dot(blade.cross(guide)), max(0.15, 0.30 + target.dot(guide)))
    return base @ Quaternion(blade, roll)


class Driver:
    def __init__(self, rest, directions, soles):
        self.rest = rest
        self.bone = directions.copy()
        for _, sf, _ in SIDES:
            for source, end in (
                ("Thigh", "Shin"),
                ("Shin", "Foot"),
                ("UpperArm", "Forearm"),
                ("Forearm", "Hand"),
            ):
                direction = rest[end + sf] - rest[source + sf]
                if not 0.03 < direction.length < 0.8:
                    raise ValueError("캐릭터 관절 길이를 확인하세요.")
                self.bone[source + sf] = direction
        self.leg_scale = (self.length("Thigh.L") + self.length("Shin.L")) / LEG
        self.arm_scale = (self.length("UpperArm.L") + self.length("Forearm.L")) / ARM
        self.mascot = self.leg_scale < 0.8
        self.soles = {sf: soles["Foot" + sf] for _, sf, _ in SIDES}
        self.root_adjust = []
        self.hand_adjust = []
        self.floor_adjust = []
        self.wrist_bends = []

    def length(self, name):
        return self.bone[name].length

    def ankle_goal(self, frame, s, sf, side):
        ankle = V(frame[s + "_ankle"])
        foot = rotation(frame[s + "_foot"])
        ankle = self.rest["Foot" + sf] + self.leg_scale * (ankle - V((side * 0.108, 0.0, 0.085)))
        # Contacts may travel backward on an in-place walk or run. The exact
        # authored XY path is the target, even during support.
        points = self.soles[sf]
        min_z = float(np.min(points @ np.array(foot.to_matrix()[2])))
        floor = -min_z
        requested = ankle.z
        ankle.z = floor if frame[s + "_contact"] else max(floor, requested)
        self.floor_adjust.append(abs(ankle.z - requested))
        return ankle, foot

    def hand_goal(self, offset, center, shoulder, chest, skull, side):
        wrist = shoulder + self.arm_scale * (offset - chest @ (X * (side * 0.188)))
        if self.mascot:
            reach = (wrist - shoulder).length
            local = chest.inverted() @ (wrist - center)
            # On the short, round body, an arm hanging straight down would pass
            # through the tunic. Fade out the bias during forward reaches.
            down = max(0.0, min(1.0, -local.z / 0.23))
            near = max(0.0, min(1.0, 1.0 - abs(local.y) / 0.35))
            local.x += side * max(0.0, 0.43 - side * local.x) * near * down
            axis = unit(center + chest @ local - shoulder, -Z)
            # Slide around the head on the original shoulder-radius sphere.
            # Translating the hand sideways would overextend a resting arm.
            toward = skull - shoulder
            distance = toward.length
            toward.normalize()
            cosine = axis.dot(toward)
            cap = max(
                -0.98, min(1.0, (distance**2 + reach**2 - 0.48**2) / max(0.0001, 2 * distance * reach))
            )
            if cosine > cap:
                outward = chest @ (side * X)
                outward -= toward * outward.dot(toward)
                tangent = axis - cosine * toward + outward * (0.38 * (cosine - cap))
                axis = cap * toward + unit(tangent, unit(outward, X)) * math.sqrt(1.0 - cap**2)
            wrist = shoulder + axis * reach
        return wrist

    def solve(self, frame):
        root = V(frame["root"])
        root = self.rest["Hips"] + self.leg_scale * (root - V((0.0, 0.0, 0.97)))
        hip, chest, head = [rotation(frame[key]) for key in ("hips", "chest", "head")]
        q = {"Hips": hip, "Spine": chest, "Neck": chest.slerp(head, 0.5), "Head": head}
        residuals = {}
        requested_z = root.z
        feet = {}
        for s, sf, side in SIDES:
            ankle, q["Foot" + sf] = self.ankle_goal(frame, s, sf, side)
            offset = hip @ (self.rest["Thigh" + sf] - self.rest["Hips"])
            feet[s] = ankle, offset
            if frame[s + "_contact"]:
                # Respect the stance ankle by lowering the pelvis only when
                # necessary. Never pull the root down to chase an airborne leg.
                reach = self.length("Thigh" + sf) + self.length("Shin" + sf) - 0.0005
                delta = ankle - root - offset
                if delta.x**2 + delta.y**2 < reach**2:
                    cap = ankle.z - offset.z + math.sqrt(reach**2 - delta.x**2 - delta.y**2)
                    root.z = max(requested_z - 0.15 * self.leg_scale, min(root.z, cap))
        self.root_adjust.append(abs(requested_z - root.z))
        spine = root + hip @ (self.rest["Spine"] - self.rest["Hips"])
        center = spine + chest @ (
            (self.rest["UpperArm.L"] + self.rest["UpperArm.R"]) * 0.5 - self.rest["Spine"]
        )
        skull = center + q["Neck"] @ (self.rest["Head"] - self.rest["Neck"]) + head @ (Z * 0.35)
        for s, sf, side in SIDES:
            thigh, shin, upper, lower, hand = [
                n + sf for n in ("Thigh", "Shin", "UpperArm", "Forearm", "Hand")
            ]
            ankle, offset = feet[s]
            base = root + offset
            # Ankle yaw and hips jointly establish the natural knee direction.
            facing = hip.slerp(q["Foot" + sf], 0.35)
            pole = base + facing @ (F + X * (side * 0.16))
            knee, end, _ = bend(base, ankle, pole, self.length(thigh), self.length(shin), hip @ F)
            residuals[s + "_foot"] = (end - ankle).length
            q[thigh] = swing(hip, self.bone[thigh], knee - base)
            q[shin] = swing(q[thigh], self.bone[shin], end - knee)

            shoulder = spine + chest @ (self.rest[upper] - self.rest["Spine"])
            offset = V(frame[s + "_wrist"])
            wrist = self.hand_goal(offset, center, shoulder, chest, skull, side)
            reference = shoulder + self.arm_scale * (offset - chest @ (X * (side * 0.188)))
            self.hand_adjust.append((wrist - reference).length)
            pole = shoulder + chest @ V((side * (0.51 if self.mascot else 0.36), 0.35, -0.65))
            elbow, end, _ = bend(
                shoulder, wrist, pole, self.length(upper), self.length(lower), chest @ (side * X - Z)
            )
            residuals[s + "_hand"] = (end - wrist).length
            q[upper] = swing(chest, self.bone[upper], elbow - shoulder)
            q[lower] = swing(q[upper], self.bone[lower], end - elbow)
            # Continue the wrist along the forearm with a slight, relaxed drop.
            direction = unit(end - elbow, -Z)
            q[hand] = swing(q[lower], self.bone[hand], direction - Z * (0.045 * (1.0 - abs(direction.z))))
        if "blade" in frame:
            forearm = q["Forearm.R"] @ unit(self.bone["Forearm.R"])
            axis = self.bone["Hand.R"]
            q["Hand.R"] = sword_hand(frame["blade"], axis, forearm)
            self.wrist_bends.append(math.degrees(forearm.angle(q["Hand.R"] @ axis)))
        return root, q, residuals

    def diagnostics(self, sequence):
        return dict(
            max_hand_error_mm=max(r[s + "_hand"] for _, _, r in sequence for s in ("l", "r")) * 1000,
            max_foot_error_mm=max(r[s + "_foot"] for _, _, r in sequence for s in ("l", "r")) * 1000,
            max_root_adjust_mm=max(self.root_adjust) * 1000,
            max_foot_lift_correction_mm=max(self.floor_adjust) * 1000,
            max_hand_clearance_adjust_mm=max(self.hand_adjust) * 1000,
            leg_scale=self.leg_scale,
            arm_scale=self.arm_scale,
            max_grip_bend_deg=max(self.wrist_bends, default=0),
        )
