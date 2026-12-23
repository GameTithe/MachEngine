import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { cpSync, existsSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { editor } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

const exe = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const root = mkdtempSync(join(process.cwd(), "studio-parity-"));
const workspace = join(root, "Studio"), project = join(workspace, "Arena");
const reference = join(root, "CLI", "Arena");
const speed = 7.25;
function checkSpeedParameter({ min, max, default: reset, unit, value }, expected) {
    assert.deepEqual({ min, max, reset, unit, value }, { min: 0.01, max: 32, reset: 5, unit: "m/s", value: expected });
}
console.log("MachStudio / CLI parity evidence", root);

function run(...args) {
    const result = JSON.parse(execFileSync(cli, [...args, "--json"], {
        windowsHide: true, encoding: "utf8", maxBuffer: 32 << 20, timeout: 600_000
    }));
    assert.equal(result.status, "succeeded", JSON.stringify(result.diagnostics));
    return result;
}

const inspect = path => run("project", "inspect", "--project", path).result;
const entity = (snapshot, id) => snapshot.scene.entities.find(e => e.id === id);
const scenePlan = ({ entity, field, value }) =>
    ["scene", "plan", "--entity", entity, "--field", field, "--value", JSON.stringify(value)];

function originalFiles(path) {
    const files = ["project.maha.json", "primitive.scene.json", "modules.lock.json", ".maha/revision.json", ".maha/pending.json"];
    const manifest = JSON.parse(readFileSync(join(path, files[0]), "utf8"));
    const hash = manifest.settings.scene_snapshot?.sha256;
    if (hash) files.push("scenes/" + hash + ".scene.json");
    return Object.fromEntries(files.map(name => {
        const file = join(path, name);
        return [name, existsSync(file) ? readFileSync(file) : null];
    }));
}

function commit(revision, ...args) {
    const plan = join(root, revision + ".plan.json");
    run(...args, "--project", reference, "--output-plan", plan);
    const applied = run("change", "apply", "--project", reference, "--plan", plan,
        "--expected-revision", String(revision - 1), "--request-id", randomUUID());
    assert.equal(applied.project_revision, revision);
    assert.equal(applied.result.player.gpu.errors, 0);
    const snapshot = inspect(reference);
    assert.equal(snapshot.revision, revision);
    assert.equal(applied.result.player.movement_speed, snapshot.parameters.movement_speed.value);
    return snapshot;
}

// Clone the unopened project so that project, asset and scene IDs must match verbatim.
run("project", "create", reference, "--preset", "action.third_person.toon", "--target", "windows-x64");
cpSync(reference, project, { recursive: true });
const legacy = join(root, "Legacy", "Arena");
cpSync(reference, legacy, { recursive: true });
const manifest = join(legacy, "project.maha.json");
const older = JSON.parse(readFileSync(manifest, "utf8"));
delete older.settings.movement_speed;
writeFileSync(manifest, JSON.stringify(older));
checkSpeedParameter(inspect(legacy).parameters.movement_speed, 1);
const seed = inspect(reference);
const floor = "73000000-0000-4000-8000-000000000100";
const rename = { op: "scene", entity: floor, field: "name", value: "이전 요청" };
const stalePlan = join(root, "before-edits.plan.json");
run(...scenePlan(rename), "--project", reference, "--output-plan", stalePlan);
checkSpeedParameter(seed.parameters.movement_speed, 5);
for (const raw of ["0.009", "32.01", "5m", "NaN", "Infinity", "1e999", ""]) {
    assert.throws(() => run("profile", "plan", "--project", reference, "--set", "movement_speed=" + raw),
        error => error.status === 1 && JSON.parse(error.stdout).diagnostics[0].code === "E_ARGUMENT");
}
for (const limit of [0.01, 32]) {
    const candidate = run("profile", "plan", "--project", reference, "--preset", "action.top_down.toon",
        "--set", "movement_speed=" + limit).result.candidate;
    assert.equal(candidate.preset.id, "action.top_down.toon");
    assert.equal(candidate.settings.movement_speed, limit);
}
const session = randomUUID(), bridge = editor(session, 20_000);
const state = () => bridge({ op: "state" });
const command = async command => bridge({ op: "action", ...guard(await state()), command });
const child = spawn(exe, ["--hidden", "--workspace", workspace, "--project", project, "--pipe", session,
    ...(process.env.MAHA_STUDIO_DEBUG ? ["--gpu-debug"] : [])],
    { windowsHide: true, stdio: ["pipe", "inherit", "inherit"] });
const closed = once(child, "exit");

async function until(predicate, timeout = 60_000) {
    const end = Date.now() + timeout;
    let current;
    while (Date.now() < end) {
        assert.equal(child.exitCode, null, "Studio exited");
        try {
            current = await state();
            if (predicate(current)) return current;
        } catch (error) {
            if (error.code !== "E_STUDIO_UNAVAILABLE" || current) throw error;
        }
        await delay(120);
    }
    throw Error("Studio timed out " + JSON.stringify([current?.job, current?.mode, current?.diagnostics]));
}

function compareDraft(studio, disk) {
    assert.equal(studio.project_id, seed.project_id);
    assert.equal(disk.project_id, seed.project_id);
    assert.equal(studio.preset, disk.preset);
    assert.deepEqual(studio.modules.bindings, disk.bindings);
    assert.deepEqual(studio.modules.activation_order, disk.lock.activation_order);
    assert.deepEqual(studio.parameters.movement_speed, disk.parameters.movement_speed);
    // Studio adds fallback display names and prefab badges. The raw save is checked below.
    const entities = studio.scene.entities.map(({ prefab, name, ...data }) =>
        entity(disk, data.id)?.name === undefined ? data : { ...data, name });
    assert.deepEqual({ ...studio.scene, entities }, disk.scene);
}

function compareSaved(studio, disk) {
    assert.equal(studio.revision, 1);
    assert.equal(studio.dirty, false);
    compareDraft(studio, disk);
    const saved = inspect(project);
    assert.equal(saved.revision, 1);
    for (const key of ["project_id", "preset", "bindings", "parameters", "settings", "scene"]) {
        assert.deepEqual(saved[key], disk[key], key);
    }
}

async function rejectUnchanged(disk, action, code, { expected, cliArgs = scenePlan(action) } = {}) {
    const before = await state();
    compareDraft(before, disk);
    const studioFiles = originalFiles(project), cliFiles = originalFiles(reference);
    await assert.rejects(bridge({ op: "action", ...(expected ?? guard(before)), command: action }), { code });
    if (cliArgs) {
        assert.throws(() => run(...cliArgs, "--project", reference),
            error => error.status === 1 && JSON.parse(error.stdout).diagnostics[0].code === code);
    }
    const after = await state();
    for (const key of ["context", "revision", "edit_revision", "selected", "dirty", "history", "scene", "modules", "parameters"])
        assert.deepEqual(after[key], before[key], code + " changed Studio " + key);
    assert.deepEqual(originalFiles(project), studioFiles, code + " changed the Studio project");
    assert.deepEqual(originalFiles(reference), cliFiles, code + " changed the CLI project");
    const checked = inspect(reference);
    for (const key of ["revision", "history", "settings", "scene", "lock"])
        assert.deepEqual(checked[key], disk[key], code + " changed CLI " + key);
    compareDraft(after, checked);
    console.log(cliArgs ? "Matched rejection" : "Studio rejected", code, action.field, action.entity);
}

async function job(op) {
    const started = await command({ op });
    assert.equal(started.status, "accepted");
    const done = await until(s => s.job.id === started.job && s.job.status !== "running", 600_000);
    assert.equal(done.job.status, "succeeded", JSON.stringify(done.job));
    return done;
}

try {
    const initial = await until(s => s.panels.scene.visible && s.renderer.submitted_frames > 5);
    assert.equal(initial.revision, 0);
    compareDraft(initial, seed);
    for (const value of [null, true, "5", 0.009, 32.01]) {
        await assert.rejects(command({ op: "profile", movement_speed: value }), { code: "E_ARGUMENT" });
    }
    const unchanged = await state();
    assert.equal(unchanged.edit_revision, initial.edit_revision);
    assert.equal(unchanged.dirty, false);
    compareDraft(unchanged, seed);
    const position = [1, 2, 0.5];
    let cube, parented, disk, revision = 0;
    for (const [field, value] of [
        ["create", [0, 0, 0.5]], ["name", "검증 상자"], ["translation", position],
        ["parent", floor], ["delete", true], ["undo"], ["redo"], ["undo"]
    ]) {
        const history = value === undefined;
        const action = history ? { op: field } : { op: "scene", field, value, ...(cube && { entity: cube }) };
        const result = await command(action);
        assert.equal(result.status, "succeeded");
        if (field === "create") {
            // The CLI accepts the new ID explicitly. Never rewrite IDs in either snapshot.
            cube = result.selected;
            assert.ok(cube && !entity(seed, cube));
        }
        const draft = await state();
        assert.equal(draft.revision, 0);
        const removed = field === "delete" || field === "redo";
        assert.equal(draft.dirty, !removed);
        disk = commit(++revision, ...(history ? ["history", field] : scenePlan({ entity: cube, field, value })));
        compareDraft(draft, disk);
        const item = entity(disk, cube);
        if (field === "create") assert.deepEqual(item.components.transform.translation, value);
        if (field === "name") assert.equal(item.name, value);
        if (field === "translation") assert.deepEqual(item.components.transform.translation, position);
        if (field === "parent") {
            assert.equal(item.parent, floor);
            assert.deepEqual(draft.viewport.items.find(e => e.id === cube).position, position);
            parented = disk.scene;
            await rejectUnchanged(disk, { op: "scene", entity: floor, field, value: cube }, "E_PARENT_CYCLE");
            for (const entity of [floor, seed.settings.combat.actors[0].id])
                await rejectUnchanged(disk, { op: "scene", entity, field: "delete", value: true }, "E_ENTITY_REFERENCED");
            // The ramp's tilted parent and nonuniform mesh scale would require local shear.
            const ramp = "73000000-0000-4000-8000-000000000123";
            await rejectUnchanged(disk, { op: "scene", entity: cube, field, value: ramp }, "E_TRANSFORM");
            // Only Studio has an unsaved editor context. Both revisions are still zero in Studio.
            assert.notEqual(initial.context, draft.context);
            await rejectUnchanged(disk, rename, "E_STALE_CONTEXT", { expected: guard(initial), cliArgs: null });
        }
        if (removed) assert.deepEqual(disk.scene, seed.scene);
        if (field === "undo") assert.deepEqual(disk.scene, parented);
        console.log("Matched", revision, field);
    }
    await command({ op: "profile", movement_speed: speed });
    disk = commit(++revision, "profile", "plan", "--set", "movement_speed=" + speed);
    checkSpeedParameter(disk.parameters.movement_speed, speed);
    assert.deepEqual(disk.scene, parented);
    compareDraft(await state(), disk);
    const original = inspect(project);
    assert.equal(original.revision, 0);
    assert.deepEqual(original.scene, seed.scene);
    assert.deepEqual(original.settings, seed.settings);
    compareSaved(await job("save"), disk);
    const saved = await job("refresh");
    compareSaved(saved, disk);
    await rejectUnchanged(disk, rename, "E_STALE_REVISION", {
        expected: { ...guard(saved), expected_revision: initial.revision },
        cliArgs: ["change", "apply", "--plan", stalePlan, "--request-id", randomUUID(),
            "--expected-revision", String(seed.revision)],
    });

    // Preview all supported camera/style combinations from the same saved revision.
    for (const preset of disk.presets) {
        if (preset.id === disk.preset) continue;
        const target = run("profile", "plan", "--project", reference, "--preset", preset.id).result.candidate;
        await command({ op: "profile", preset: preset.id });
        const draft = await state();
        assert.equal(draft.preset, target.preset.id);
        assert.deepEqual(draft.modules.bindings, target.bindings);
        assert.deepEqual(draft.modules.roots, target.modules);
        assert.deepEqual(draft.modules.activation_order, preset.activation_order);
        assert.equal(draft.parameters.movement_speed.value, target.settings.movement_speed);
        assert.deepEqual(draft.scene, saved.scene);
        await command({ op: "undo" });
        compareSaved(await state(), disk);
    }
    console.log("Matched movement speed and", disk.presets.length, "action profiles");

    await command({ op: "play" });
    const playing = await until(s => s.mode === "playing" && s.runtime.tick > 10, 600_000);
    assert.deepEqual(playing.scene, saved.scene);
    await assert.rejects(command({ op: "scene", field: "delete", entity: cube, value: true }), { code: "E_BUSY" });
    await command({ op: "stop" });
    const stopped = await until(s => s.mode === "stopped");
    assert.equal(stopped.runtime.gpu.errors, 0);
    assert.equal(stopped.renderer.errors, 0);
    assert.deepEqual(stopped.scene, saved.scene);
    compareSaved(stopped, disk);
    const capture = join(root, "replay.bmp");
    const replay = run("run", "--project", project, "--headless", "--ticks", "2", "--capture", capture).result;
    assert.equal(replay.movement_speed, speed);
    assert.equal(replay.gpu.errors, 0);
    assert.equal(replay.gpu.submitted_frames, 2);
    assert.equal(readFileSync(capture).subarray(0, 2).toString(), "BM");
    assert.equal(replay.ticks, 2);
    child.stdin.write("q");
    const [status] = await Promise.race([closed, delay(10_000, [null], { ref: false })]);
    assert.equal(status, 0, "Studio shutdown or GPU validation failure");
    console.log("MachStudio / CLI parity passed", cube, stopped.renderer.adapter);
} finally {
    if (child.exitCode === null) child.kill();
}
