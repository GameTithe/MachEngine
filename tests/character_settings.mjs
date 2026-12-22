import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";

// Pass a packaged MachEngine.exe, or a development Player plus its selected.lock.json and Arena session.
const [exe, lock, session] = process.argv.slice(2).map(path => resolve(path));
assert.ok(exe && !!lock === !!session, "Expected <Player.exe> [lock.json session.json]");
const selection = lock ?? join(dirname(exe), "modules.lock.json");
const source = session ?? join(dirname(exe), "session.json");
const base = JSON.parse(readFileSync(source, "utf8"));
const root = mkdtempSync(join(process.cwd(), "character-settings-"));
console.log("Character settings evidence", root);
base.scene = resolve(dirname(source), base.scene);
base.asset_project = resolve(dirname(source), base.asset_project ?? ".");
delete base.arena.replays;
for (const field of ["capture", "benchmark_seconds", "warmup_seconds", "module_settings"]) delete base[field];
const ticks = 5;
const key = (key, tick = 1) => ({ tick, key, down: true });
const click = { ...key("LEFT", ticks), viewport_uv: [0.5, 0.5] };
const near = (a, b) => assert.ok(Math.abs(a - b) < 1e-5, `Expected ${a} near ${b}`);

function run(name, settings, events = [], capture = false, rejected = "", ticks = 5) {
    const path = join(root, name + ".json");
    const request = { ...base, headless: true, ticks, module_settings: settings, character_replay: events,
        gpu_debug: process.env.MAHA_STUDIO_DEBUG === "1" };
    if (capture) request.capture = join(root, name + ".bmp");
    writeFileSync(path, JSON.stringify(request));
    const child = spawnSync(exe, [selection, path], {
        windowsHide: true, cwd: root, encoding: "utf8", maxBuffer: 32 << 20, timeout: 60_000
    });
    if (child.error) throw child.error;
    if (rejected) {
        assert.equal(child.status, 1, name);
        assert.ok(child.stderr.includes(rejected), child.stderr);
        return;
    }
    assert.equal(child.status, 0, name + " " + child.stderr);
    writeFileSync(join(root, name + ".result.json"), child.stdout);
    const result = JSON.parse(child.stdout);
    assert.equal(result.ticks, ticks);
    if (capture) {
        assert.equal(result.gpu.errors, 0);
        assert.equal(result.gpu.submitted_frames, ticks);
        assert.equal(result.capture_tick, ticks);
        assert.ok(readFileSync(request.capture).length > 54);
    }
    return result;
}

const original = run("legacy", undefined, [], true);
const defaults = original.camera;
const input = { movement_mode: "arrows", aim_mode: "movement" };
const still = run("unbound", input, [key("W")]);
assert.deepEqual(still.character_motor.foot_position, original.character_motor.foot_position);
assert.equal(still.camera.aim_source, defaults.aim_source);
assert.equal(original.character_motor.movement_mode, "wasd");
assert.equal(defaults.aim_mode, "auto");

const wasd = run("wasd", {}, [key("A")]);
const moving = run("arrow", input, [key("ARROW_LEFT"), click, key("E", ticks)], true);
assert.equal(moving.character_motor.movement_mode, "arrows");
assert.deepEqual(moving.character_motor.foot_position, wasd.character_motor.foot_position);
assert.ok(moving.character_motor.foot_position[1] < original.character_motor.foot_position[1]);
assert.equal(moving.character_motor.interact_pressed, true);
assert.equal(moving.camera.aim_source, "movement");
assert.deepEqual(moving.camera.aim_ray.unit_direction, [0, -1, 0]);
assert.equal(moving.camera.attack_requested, true);
if (moving.arena.current.combat_enabled) {
    assert.ok(moving.arena.current.combat.events.some(e => e.kind === "attack_started" &&
        e.source === moving.character_motor.entity && e.tick === ticks));
}
const blocked = run("captured", input, [key("UI_CAPTURE"), key("E", ticks), key("ARROW_UP", ticks), click]);
assert.equal(blocked.character_motor.interact_pressed, false);
assert.equal(blocked.camera.attack_requested, false);
assert.deepEqual(blocked.character_motor.foot_position, original.character_motor.foot_position);
const idle = run("fallback", input, [key("E"), click], true);
assert.equal(idle.character_motor.interact_pressed, false);
assert.equal(idle.camera.aim_source, defaults.aim_source);
assert.ok(idle.camera.aim_ray);

if (defaults.provider !== "maha.camera.top_down") {
    const look = [{ tick: 1, key: "DX", delta: 40 }];
    const normal = run("look", {}, look).camera;
    const fast = run("fast", { rotation_speed: 2 }, look, true).camera;
    near(normal.yaw_rad, 0.2);
    near(fast.yaw_rad, 0.4);
    near(Math.atan2(fast.aim_ray.unit_direction[1], fast.aim_ray.unit_direction[0]), 0.4);
    const strafe = run("turned", { ...input, rotation_speed: 2 }, [...look, key("ARROW_RIGHT")]);
    const [x, y, z] = strafe.camera.aim_ray.unit_direction;
    near(x, -Math.sin(0.4));
    near(y, Math.cos(0.4));
    near(z, 0);
}
if (defaults.provider === "maha.camera.third_person") {
    const closer = run("close", { camera_distance: 2 }, [], true).camera;
    near(defaults.requested_distance_m, 4);
    near(closer.requested_distance_m, 2);
    near(closer.arm_length_m, 2);
    near(Math.hypot(...closer.position_m.map((v, i) => v - defaults.position_m[i])), 2);
    assert.ok(!readFileSync(join(root, "legacy.bmp")).equals(readFileSync(join(root, "close.bmp"))));

    // Same scene and ticks, independent gates for navigation, the enemy and the player's attack.
    const tickCount = 210;
    const baseline = run("battle", {}, [], false, "", tickCount).arena.current;
    const peaceful = run("peaceful", { combat_enabled: false }, [click], false, "", tickCount).arena.current;
    const parked = run("parked", { navigation_enabled: false }, [click], false, "", tickCount).arena.current;
    const both = run("both-off", { navigation_enabled: false, combat_enabled: false }, [key("W"), click]).arena.current;
    assert.ok(baseline.navigation.length > 0);
    assert.ok(baseline.player_health < 100 && baseline.combat.events.length > 0);
    assert.equal(peaceful.combat_enabled, false);
    assert.equal(peaceful.navigation_enabled, true);
    assert.ok(peaceful.navigation.length > 0);
    assert.equal(peaceful.player_health, 100);
    assert.equal(peaceful.enemy_health, 30);
    assert.deepEqual(peaceful.combat.events, []);
    assert.equal(parked.combat_enabled, true);
    assert.equal(parked.navigation_enabled, false);
    assert.ok(parked.combat.events.some(event => event.kind === "attack_started"));
    assert.deepEqual(parked.navigation, []);
    for (const arena of [parked, both]) {
        near(arena.enemy_position[0], 3.25);
        near(arena.enemy_position[1], 0);
    }
    assert.ok(both.player_position[0] > original.arena.current.player_position[0]);
    assert.deepEqual(both.combat.events, []);
    assert.deepEqual(both.navigation, []);
    run("bad-combat", { combat_enabled: 0 }, [], false, "/module_settings/combat_enabled");
    run("bad-navigation", { navigation_enabled: "yes" }, [], false, "/module_settings/navigation_enabled");
}
run("malformed", [], [], false, "/module_settings");
for (const [field, value] of [["camera_distance", 0], ["rotation_speed", 6], ["movement_mode", "other"],
    ["aim_mode", false]]) {
    run("bad-" + field, { [field]: value }, [], false, "/module_settings/" + field);
}
console.log("Character settings passed", defaults.provider, original.gpu.adapter);
