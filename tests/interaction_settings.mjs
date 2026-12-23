import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";

// Use an unmodified third-person or top-down Arena with the switch in its resolved graph.
const [exe, lock, session] = process.argv.slice(2).map(path => resolve(path));
assert.ok(exe && !!lock === !!session, "Expected <Player.exe> [lock.json session.json]");
const selection = lock ?? join(dirname(exe), "modules.lock.json");
const source = session ?? join(dirname(exe), "session.json");
const graph = JSON.parse(readFileSync(selection, "utf8"));
const camera = graph.bindings["camera.primary"].provider;
assert.ok(graph.activation_order.includes("maha.interaction.switch"),
    "Enable the switch in the project before building the test Player");
const base = JSON.parse(readFileSync(source, "utf8"));
const root = mkdtempSync(join(process.cwd(), "interaction-settings-"));
console.log("Interaction evidence", root);
base.scene = resolve(dirname(source), base.scene);
base.asset_project = resolve(dirname(source), base.asset_project ?? ".");
delete base.arena.replays;
for (const field of ["capture", "benchmark_seconds", "warmup_seconds", "debug_overlay"]) delete base[field];
const original = readFileSync(base.scene);
const divider = "73000000-0000-4000-8000-000000000110";
const ticks = 6;
const turn = { tick: 1, key: "DX", delta: 125 };
const press = { tick: 2, key: "E", down: true };
const release = { tick: 3, key: "E", down: false };

function run(name, events, capture = false, scene = base.scene, settings = {}) {
    const path = join(root, name + ".json");
    const request = { ...base, scene, ticks, headless: true, character_replay: events,
        gpu_debug: process.env.MAHA_STUDIO_DEBUG === "1",
        module_settings: { navigation_enabled: false, ...settings } };
    if (capture) request.capture = join(root, name + ".bmp");
    writeFileSync(path, JSON.stringify(request));
    const child = spawnSync(exe, [selection, path], {
        windowsHide: true, cwd: root, encoding: "utf8", maxBuffer: 32 << 20, timeout: 60_000
    });
    if (child.error) throw child.error;
    assert.equal(child.status, 0, name + " " + child.stderr);
    writeFileSync(join(root, name + ".result.json"), child.stdout);
    const result = JSON.parse(child.stdout);
    assert.equal(result.ticks, ticks);
    assert.equal(result.camera.provider, camera);
    assert.ok(result.activation_order.includes("maha.interaction.switch"));
    assert.deepEqual(result.registered_modules, result.activation_order);
    if (capture) {
        assert.equal(result.gpu.errors, 0);
        assert.equal(result.gpu.submitted_frames, ticks);
        assert.equal(result.capture_tick, ticks);
        assert.ok(readFileSync(request.capture).length > 54);
    }
    return result;
}

function moved(id, position, name, rotation) {
    const data = JSON.parse(original);
    const transform = data.entities.find(e => e.id === id).components.transform;
    transform.translation = position;
    if (rotation) transform.rotation = rotation;
    const path = join(root, name + ".scene.json");
    writeFileSync(path, JSON.stringify(data));
    return path;
}

if (camera === "maha.camera.top_down") {
    // Place a divider to the player's right (+Y), outside the fixed camera yaw (+X).
    const right = moved(divider, [-3.25, 3.25, 1.15], "right", [0, 0, Math.SQRT1_2, Math.SQRT1_2]);
    const cursor = { tick: 2, key: "LEFT", down: false, viewport_uv: [0.58, 0.53] };
    const away = { ...cursor, viewport_uv: [0.42, 0.53] };
    const on = run("cursor", [cursor, press], true, right);
    assert.deepEqual(on.interaction.active_entities, [divider]);
    assert.equal(on.interaction.tinted_draws, 1);
    assert.equal(run("away", [away, press], true, right).interaction.status, "miss");
    assert.equal(run("no-pointer", [cursor, { ...press, tick: 3 }], true, right).interaction.attempts, 0);
    const moving = run("movement", [away, { tick: 2, key: "D", down: true }, press],
        true, right, { aim_mode: "movement" });
    assert.deepEqual(moving.interaction.active_entities, [divider]);
    assert.ok(readFileSync(base.scene).equals(original));
    console.log("Top-down switch cursor, absent pointer, movement override and DX12 tint passed", on.gpu.adapter);
    process.exit(0);
}
assert.equal(camera, "maha.camera.third_person");
const idle = run("idle", [turn], true);
assert.equal(idle.interaction.status, "idle");
const on = run("on", [turn, press], true);
assert.equal(on.interaction.entity, divider);
assert.equal(on.interaction.status, "on");
assert.equal(on.interaction.active, true);
assert.equal(on.interaction.attempts, 1, "Holding E must not repeatedly toggle");
assert.ok(on.interaction.distance_m > 3.6 && on.interaction.distance_m < 3.9);
assert.deepEqual(on.interaction.active_entities, [divider]);
assert.equal(on.interaction.tinted_draws, 1);
const changed = on.render_snapshot.draws.filter((draw, i) => draw.color.some((c, k) =>
    c !== idle.render_snapshot.draws[i].color[k]));
assert.equal(changed.length, 1);
assert.ok(Math.abs(changed[0].world[3][1] - 4.2) < 1e-5, "Only the divider surface should change");
const off = run("off", [turn, press, release, { ...press, tick: 4 }], true);
assert.equal(off.interaction.attempts, 2);
assert.equal(off.interaction.entity, divider);
assert.equal(off.interaction.status, "off");
assert.equal(off.interaction.active, false);
assert.deepEqual(off.interaction.active_entities, []);
assert.deepEqual(off.render_snapshot.draws, idle.render_snapshot.draws);
const before = readFileSync(join(root, "idle.bmp"));
assert.ok(!before.equals(readFileSync(join(root, "on.bmp"))));
assert.ok(before.equals(readFileSync(join(root, "off.bmp"))));

assert.equal(run("captured", [turn, { tick: 2, key: "UI_CAPTURE", down: true }, press]).interaction.attempts, 0);
const refocus = [turn, press, { tick: 3, key: "FOCUS", down: false },
    { tick: 4, key: "FOCUS", down: true }, { ...press, tick: 4 }];
const held = run("refocus-held", refocus).interaction;
assert.equal(held.attempts, 1);
assert.deepEqual(held.active_entities, [divider]);
const rearmed = run("refocus-released", [...refocus, { ...release, tick: 5 }, { ...press, tick: 6 }]).interaction;
assert.equal(rearmed.attempts, 2);
assert.equal(rearmed.status, "off");
assert.equal(run("miss", [press]).interaction.status, "miss");
const far = moved(divider, [2, 4.2, 1.15], "far");
assert.equal(run("far", [turn, press], false, far).interaction.status, "miss");
const blocked = moved(base.arena.enemy, [-1.63, 1.17, 0], "blocked");
const hit = run("blocked", [turn, press], false, blocked).interaction;
assert.equal(hit.status, "blocked");
assert.equal(hit.entity, null);
assert.deepEqual(hit.active_entities, []);
assert.ok(readFileSync(base.scene).equals(original));
console.log("Switch press, release, obstruction, distance, focus, UI capture and reversible DX12 tint passed", on.gpu.adapter);
