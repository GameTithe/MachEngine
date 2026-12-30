import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import { mkdtempSync, readFileSync, readdirSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const cli = resolve(process.argv[2]);
const software = process.env.MAHA_TEST_WARP === "1";
const root = mkdtempSync(join(process.cwd(), "studio-module-fields-"));
const project = join(root, "Arena");
const third = "action.third_person.toon", first = "action.first_person.pbr";
console.log("Module settings CLI evidence", root);

function invoke(expected, ...args) {
    const result = spawnSync(cli, [...args, "--json"], {
        windowsHide: true, encoding: "utf8", maxBuffer: 32 << 20, timeout: 600_000
    });
    if (result.error) throw result.error;
    const reply = JSON.parse(result.stdout);
    const details = JSON.stringify({ args, stderr: result.stderr, diagnostics: reply.diagnostics });
    assert.equal(result.status, expected ? 1 : 0, details);
    if (expected) assert.equal(reply.diagnostics[0].code, expected, details);
    return reply.result;
}

const run = (...args) => invoke(null, ...args);
const inspect = () => run("project", "inspect", "--project", project);
const plan = (field, ...args) => ["profile", "plan", "--project", project, "--set", field, ...args];
const candidate = (...args) => run(...plan(...args)).candidate;

run("project", "create", project, "--preset", third);
const seed = inspect();
const file = join(project, "project.maha.json");
const original = readFileSync(file);
for (const [key, initial] of Object.entries({
    camera_distance: 4, rotation_speed: 1, movement_mode: "wasd", aim_mode: "auto", movement_speed: 5,
    damage: 10, combat_enabled: true, navigation_enabled: true, interaction_enabled: false
})) {
    const field = seed.parameters[key];
    assert.equal(field.value, initial, key);
    assert.equal(field.default, initial, key);
    assert.ok(field.label && field.group && field.owner, key);
}
for (const [key, min, max] of [["camera_distance", 1, 12], ["rotation_speed", 0.1, 5]]) {
    assert.equal(seed.parameters[key].min, min);
    assert.equal(seed.parameters[key].max, max);
    for (const limit of [min, max]) {
        assert.equal(candidate(key + "=" + limit).settings.module_settings[key], limit);
    }
}
for (const key of ["combat_enabled", "navigation_enabled"]) {
    assert.equal(candidate(key + "=false").settings.module_settings[key], false);
}
assert.equal(candidate("movement_mode=arrows").settings.module_settings.movement_mode, "arrows");
assert.equal(candidate("aim_mode=movement").settings.module_settings.aim_mode, "movement");
const interaction = candidate("interaction_enabled=true");
assert.equal(interaction.modules.filter(module => module.id === "maha.interaction.switch").length, 1);
assert.equal(interaction.settings.module_settings?.interaction_enabled, undefined);
assert.equal(candidate("damage=18").settings.combat.rules.damage, 18);
assert.equal(candidate("combat.rules.damage=19").settings.combat.rules.damage, 19);
assert.equal(candidate("movement_speed=7.5").settings.movement_speed, 7.5);
assert.equal(run(...plan("camera.primary=maha.camera.first_person")).status, "blocked");
invoke("E_CAMERA_BINDING", ...plan("camera.primary=unknown"));

for (const text of [
    "missing_key=1", "camera_distance", "camera_distance=", "=4", "camera_distance=0.99",
    "camera_distance=12.01", "camera_distance=5m", "camera_distance=1e999", "rotation_speed=NaN",
    "rotation_speed=0.09", "rotation_speed=5.01", "rotation_speed=true", "movement_mode=mouse",
    "movement_mode=1", "movement_mode=wasd=arrows", "aim_mode=unknown", "combat_enabled=1",
    "navigation_enabled=[]", "interaction_enabled=yes",
    "damage=17.2", "combat.rules.damage=0", "module_settings.camera_distance=3", "settings/arena=1"
]) invoke("E_ARGUMENT", ...plan(text));
invoke("E_ARGUMENT", ...plan("camera.primary=maha.camera.first_person", "--preset", first));
invoke("E_ARGUMENT", ...plan("camera_distance=3", "--preset", first));
invoke("E_ARGUMENT", ...plan("rotation_speed=2", "--preset", "action.top_down.toon"));
assert.deepEqual(readFileSync(file), original);
assert.equal(inspect().revision, 0);

const foundation = join(root, "Primitive");
run("project", "create", foundation, "--preset", "foundation.primitive");
const base = ["profile", "plan", "--project", foundation, "--set"];
assert.equal(run(...base, "movement_speed=2.25").candidate.settings.movement_speed, 2.25);
invoke("E_ARGUMENT", ...base, "camera_distance=2");

function commit(revision, ...args) {
    const output = join(root, revision + ".plan.json");
    const proposed = candidate(...args, "--output-plan", output);
    const applied = run("change", "apply", "--project", project, "--plan", output,
        "--request-id", randomUUID(), "--expected-revision", String(revision - 1),
        ...(software ? ["--software-dx12"] : []));
    assert.equal(applied.player.gpu.software_adapter, software);
    assert.equal(applied.player.gpu.errors, 0);
    assert.equal(applied.player.gpu.submitted_frames, 2);
    const saved = inspect();
    assert.equal(saved.revision, revision);
    assert.deepEqual(saved.settings, proposed.settings);
    assert.deepEqual(saved.bindings, proposed.bindings);
    console.log("Applied", revision, saved.preset, args[0], applied.player.gpu.adapter);
    return saved;
}

function replay(test, expected) {
    const receipt = JSON.parse(readFileSync(join(project, ".maha", "build.json")));
    const build = dirname(receipt.build_lock);
    const selection = join(build, "selected.lock.json");
    const session = readdirSync(build).find(name => /^session-.*\.json$/.test(name));
    assert.ok(session, "Missing Player session");
    const request = JSON.parse(readFileSync(join(build, session)));
    for (const [key, value] of Object.entries(expected))
        assert.equal(request.module_settings[key], value, key);
    const script = fileURLToPath(new URL("./" + test + ".mjs", import.meta.url));
    const child = spawnSync(process.execPath, [script, receipt.artifact, selection, join(build, session)],
        { windowsHide: true, stdio: "inherit", timeout: 180_000 });
    if (child.error) throw child.error;
    assert.equal(child.status, 0, test);
}

const changed = commit(1, "camera_distance=6.25");
assert.equal(changed.parameters.camera_distance.value, 6.25);
replay("character_settings", { camera_distance: 6.25, rotation_speed: 1, movement_mode: "wasd" });
const away = commit(2, "movement_mode=arrows", "--preset", first);
assert.equal(away.preset, first);
assert.equal(away.parameters.movement_mode.value, "arrows");
assert.equal(away.settings.module_settings.camera_distance, 6.25);
assert.equal(away.parameters.camera_distance, undefined);
replay("character_settings", { camera_distance: undefined, movement_mode: "arrows" });
invoke("E_ARGUMENT", ...plan("camera_distance=5"));
const restored = commit(3, "rotation_speed=1.75", "--preset", third);
assert.equal(restored.preset, third);
assert.equal(restored.parameters.camera_distance.value, 6.25);
assert.equal(restored.parameters.movement_mode.value, "arrows");
assert.equal(restored.parameters.rotation_speed.value, 1.75);
assert.deepEqual(restored.scene, seed.scene);
const enabled = commit(4, "interaction_enabled=true");
assert.equal(enabled.parameters.interaction_enabled.value, true);
assert.equal(enabled.lock.activation_order.includes("maha.interaction.switch"), true);
replay("interaction_settings", { camera_distance: 6.25, rotation_speed: 1.75 });
const top = commit(5, "aim_mode=movement", "--preset", "action.top_down.toon");
assert.equal(top.parameters.interaction_enabled.value, true);
assert.equal(top.parameters.camera_distance, undefined);
assert.equal(top.parameters.rotation_speed.enabled, false);
assert.ok(top.parameters.rotation_speed.reason);
replay("interaction_settings", { aim_mode: "movement", camera_distance: undefined, rotation_speed: undefined });
const disabled = commit(6, "interaction_enabled=false");
assert.equal(disabled.parameters.interaction_enabled.value, false);
assert.equal(disabled.lock.activation_order.includes("maha.interaction.switch"), false);
assert.deepEqual(disabled.scene, seed.scene);
replay("character_settings", { movement_mode: "arrows", camera_distance: undefined, rotation_speed: undefined });
console.log("Module setting plans, rejection, persistence and real Player behavior passed");
