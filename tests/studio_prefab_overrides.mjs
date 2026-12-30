import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { mkdtempSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { editor } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

const exe = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const workspace = mkdtempSync(join(process.cwd(), "studio-prefab-"));
const project = join(workspace, "Arena");
const divider = "73000000-0000-4000-8000-000000000110";
const panel = "73000000-0000-4000-8000-000000000111";
const session = randomUUID(), bridge = editor(session, 20_000);
const state = () => bridge({ op: "state" });
const act = (s, command) => bridge({ op: "action", ...guard(s), command });
const command = async action => act(await state(), action);
const entity = (s, id) => s.scene.entities.find(e => e.id === id);
const linked = (s, root) => s.scene.entities.find(e => e.prefab?.root === root && e.prefab.source === panel).id;
const color = (s, id) => entity(s, id).components.mesh_renderer.color;
execFileSync(cli, ["project", "create", project, "--preset", "action.third_person.toon"], { windowsHide: true });
const child = spawn(exe, ["--hidden", "--workspace", workspace, "--project", project, "--pipe", session,
    ...(process.env.MAHA_STUDIO_DEBUG ? ["--gpu-debug"] : [])],
    { windowsHide: true, stdio: ["pipe", "inherit", "inherit"] });
const closed = once(child, "exit");

function run(...args) {
    const result = JSON.parse(execFileSync(cli, [...args, "--project", project, "--json"],
        { windowsHide: true, encoding: "utf8", maxBuffer: 32 << 20, timeout: 60_000 }));
    assert.equal(result.status, "succeeded", JSON.stringify(result.diagnostics));
    return result.result;
}

async function until(predicate, timeout = 60_000) {
    const end = Date.now() + timeout;
    let current;
    while (Date.now() < end) {
        assert.equal(child.exitCode, null, "Studio exited");
        try {
            current = await state();
            if (predicate(current)) return current;
        } catch (e) {
            if (e.code !== "E_STUDIO_UNAVAILABLE" || current) throw e;
        }
        await delay(100);
    }
    throw Error("Studio timed out " + JSON.stringify([current?.job, current?.selected, current?.diagnostics]));
}

async function invoke(id, expected) {
    const control = s => s.controls.find(c => c.panel === "inspector" && c.id === id && c.enabled);
    const current = await until(s => control(s));
    assert.deepEqual(control(current).command, expected);
    await act(current, control(current).command);
}

async function save(revision) {
    const pending = await command({ op: "save" });
    assert.equal(pending.status, "accepted");
    // The first save includes a clean native Player build on a hosted VM.
    const limit = process.env.MAHA_TEST_WARP === "1" && revision === 1 ? 1_200_000 : 600_000;
    const s = await until(s => s.job.id === pending.job && s.job.status !== "running", limit);
    console.log("Prefab save", revision, "elapsed (ms)", s.job.elapsed_ms);
    assert.equal(s.job.status, "succeeded", JSON.stringify(s.job));
    assert.equal(s.revision, revision);
    assert.equal(s.dirty, false);
    assert.equal(s.renderer.errors, 0);
    assert.equal(s.renderer.software, process.env.MAHA_TEST_WARP === "1");
    if (s.renderer.software) assert.equal(s.verification.verified, false);
    return s;
}

try {
    console.log("MachStudio prefab evidence", workspace);
    await until(s => s.panels.inspector.visible && s.renderer.submitted_frames > 5);
    await command({ op: "prefab", entity: divider, action: "create" });
    const first = (await command({ op: "prefab", entity: divider, action: "instantiate", value: [5, 0, 0] })).selected;
    const second = (await command({ op: "prefab", entity: divider, action: "instantiate", value: [-5, 0, 0] })).selected;
    const instanced = await state();
    const a = linked(instanced, first), b = linked(instanced, second);
    const red = [.85, .2, .1, 1], blue = [.2, .35, .95, 1];
    const name = "첫 번째 벽";
    for (const [id, field, value] of [[a, "color", red], [a, "name", name], [b, "color", blue]]) {
        await command({ op: "scene", entity: id, field, value });
    }
    const saved = await save(1);
    await command({ op: "select", entity: panel });
    await assert.rejects(command({ op: "scene", entity: panel, field: "color", value: [0, 1, 0, 1] }),
        { code: "E_PREFAB_CONFLICT" });
    const conflict = await state();
    assert.deepEqual(conflict.scene, saved.scene);
    assert.equal(conflict.dirty, false);
    await invoke("prefab.instance." + a, { op: "select", entity: a });
    const detail = entity(await state(), a).prefab.override_details.find(o => o.field === "color");
    assert.deepEqual(detail.inherited, color(saved, panel));
    assert.deepEqual(detail.value, red);
    assert.equal(detail.base_revision, 1);
    await invoke("prefab.revert.name", { op: "prefab", entity: a, action: "revert", value: "name" });
    const partial = await state();
    assert.deepEqual(entity(partial, a).prefab.overrides, ["color"]);
    assert.deepEqual(color(partial, a), red);
    await command({ op: "undo" });
    assert.deepEqual((await state()).scene, saved.scene);
    const promotion = run("prefab", "plan", "--entity", a, "--action", "apply_override",
        "--value", JSON.stringify("color")).candidate;
    await invoke("prefab.apply.color", { op: "prefab", entity: a, action: "apply_override", value: "color" });
    const applied = await state();
    assert.deepEqual(color(applied, panel), red);
    assert.deepEqual(color(applied, b), blue);
    assert.equal(entity(applied, a).name, name);
    assert.deepEqual(entity(applied, a).prefab.overrides, ["name"]);
    assert.equal(entity(applied, b).prefab.override_details[0].base_revision, 2);
    await command({ op: "undo" });
    assert.deepEqual((await state()).scene, saved.scene);
    await command({ op: "redo" });
    assert.deepEqual((await state()).scene, applied.scene);
    const promoted = await save(2);
    const disk = run("project", "inspect");
    assert.deepEqual(disk.settings, promotion.settings);
    assert.deepEqual(color(disk, panel), red);
    assert.deepEqual(color(disk, b), blue);
    assert.equal(entity(disk, a).name, name);
    writeFileSync(join(workspace, "promotion.json"), JSON.stringify(disk, null, 2));
    await command({ op: "select", entity: b });
    await invoke("prefab.revert.color", { op: "prefab", entity: b, action: "revert", value: "color" });
    const reverted = await state();
    assert.deepEqual(color(reverted, b), red);
    assert.equal(entity(reverted, a).name, name);
    assert.deepEqual(entity(reverted, b).prefab.overrides, []);
    await command({ op: "undo" });
    assert.deepEqual((await state()).scene, promoted.scene);
    child.stdin.write("q");
    const [status] = await Promise.race([closed, delay(10_000, [null], { ref: false })]);
    assert.equal(status, 0, "Studio shutdown or GPU validation failure");
    console.log("MachStudio prefab inspector and CLI plan passed", promoted.renderer.adapter);
} finally {
    if (child.exitCode === null) child.kill();
}
