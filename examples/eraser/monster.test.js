import { test } from "node:test";
import assert from "node:assert/strict";
import { Vector3 } from "three";
import { createMonster } from "./monster.js";

const point = (x, z) => new Vector3(x, 0, z);
test("a grazing cut follows its owner, leaves live graphite, and is permanent", () => {
  const m = createMonster();
  const cut = () => m.erase(point(1, -4), point(1, 3), 0.7, 0.23);
  assert.ok(m.touches(point(0.49, 0), 0.06));
  assert.ok(cut() > 0);
  assert.ok(m.fraction > 0 && m.fraction < 0.62);
  assert.equal(cut(), 0);
  m.root.position.set(2, 0, 3);
  m.root.rotation.y = Math.PI / 2;
  m.animate(0.75, true);
  assert.equal(m.touches(point(2, 2.51), 0.06), false);
  assert.ok(m.touches(point(2, 3.49), 0.06));
  m.dispose();
});

test("a full sweep crosses two separate bodies even with distant endpoints", () => {
  const pair = [createMonster(), createMonster()];
  pair[0].root.position.set(-0.43, 0, 0.35);
  pair[1].root.position.set(0.43, 0, -0.35);
  for (const m of pair) {
    assert.equal(m.fraction, 0);
    m.erase(point(0, 8), point(0, -8), 0.75, 0.32);
    assert.ok(m.fraction >= 0.62);
    m.dispose();
  }
});

test("a frontal sweep completely clears a centered body", () => {
  const m = createMonster();
  m.erase(point(0, -2), point(0, 2), 0.85, 0.35);
  assert.equal(m.fraction, 1);
  assert.equal(m.touches(point(0, 0), 1), false);
  m.dispose();
});
