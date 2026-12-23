import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { guard } from "../tools/studio-agent/commands.ts";
import { runStudio } from "./studio_session.mjs";

const studio = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const root = mkdtempSync(join(process.cwd(), "studio-persist-"));
const workspace = join(root, "작업"), external = join(root, "다른 폴더");
const name = "첫 프로젝트", project = join(workspace, name);
const manifest = join(project, "project.maha.json");
const open = path => ({ op: "open_project", path });
const inspect = () => JSON.parse(execFileSync(cli, ["project", "inspect", "--project", project, "--json"],
    { windowsHide: true, encoding: "utf8", maxBuffer: 32 << 20 })).result;
const note = { text: "마을의 두 번째 상자" };
const broken = join(root, "손상"), badFile = join(broken, "project.maha.json");
mkdirSync(broken);
writeFileSync(badFile, "{bad");
console.log("MachStudio persistence evidence", root);

async function pause({ act, until }) {
    await act({ op: "play" });
    await until(s => s.mode === "playing" && s.runtime.tick > 5, 600_000);
    await act({ op: "pause" });
    return until(s => s.mode === "paused");
}

let saved, bytes, checkpoint;
function compare(s) {
    assert.equal(s.startup, false);
    assert.equal(resolve(s.project_path), project);
    assert.equal(s.dirty, false);
    assert.equal(s.mode, "stopped");
    for (const key of ["project_id", "revision", "scene", "assets", "preset", "settings", "modules",
        "parameters", "script", "history"]) assert.deepEqual(s[key], saved[key], key);
    assert.equal(s.build.build_id, saved.build.build_id);
    assert.deepEqual(readFileSync(manifest), bytes);
}

await runStudio(studio, workspace, [], async api => {
    const { state, act, job, bridge } = api;
    const start = await state();
    assert.equal(start.startup, true);
    assert.equal(start.project, null);
    for (const id of ["project.new", "project.open", "project.path"]) {
        assert.ok(start.controls.some(c => c.id === id), id);
    }
    writeFileSync(join(root, "start.png"), Buffer.from((await bridge({ op: "screenshot" })).data, "base64"));
    assert.equal(existsSync(join(workspace, "Arena")), false);
    await assert.rejects(act(open("../escape")), { code: "E_ARGUMENT" });
    await assert.rejects(act({ op: "save" }), { code: "E_PROJECT" });
    const missing = join(root, "없는 폴더");
    assert.equal((await job(open(missing), "failed")).startup, true);
    assert.equal(existsSync(missing), false);
    const created = await job({ op: "create_project", name, preset: "action.third_person.toon",
        fields: { camera_distance: 5.5 }, request_id: randomUUID(), target: "windows-x64" });
    assert.equal(created.revision, 0);
    assert.equal(created.parameters.camera_distance.value, 5.5);
    for (const [module, data] of [["future.module", note], ["studio.notes", { text: 42 }],
        ["studio.notes", { ...note, extra: true }], ["studio.notes", { text: "가".repeat(1400) }]]) {
        await assert.rejects(act({ op: "project_section", module, data }), { code: "E_PROJECT_SECTION" });
    }
    assert.equal((await state()).dirty, false);
    const asset = created.assets[0], source = "assets/arena/다른 원본.gltf";
    copyFileSync(join(project, asset.source), join(project, source));
    const imported = await job({ op: "asset_reimport", asset_id: asset.asset_id, expected_key: asset.key, source });
    assert.equal(imported.assets[0].source, source);
    const cube = (await act({ op: "scene", field: "create", value: [0, 0, .5] })).selected;
    await act({ op: "scene", entity: cube, field: "name", value: "보물 상자" });
    await act({ op: "prefab", entity: cube, action: "create" });
    const entity = (await act({ op: "prefab", entity: cube, action: "instantiate" })).selected;
    const color = [.9, .2, .1, 1];
    await act({ op: "scene", entity, field: "color", value: color });
    await act({ op: "profile", preset: "action.third_person.pbr", fields: {
        movement_speed: 7, damage: 17, movement_mode: "arrows", interaction_enabled: true
    } });
    await act({ op: "project_section", module: "studio.notes", data: note });
    await act({ op: "undo" });
    assert.equal((await state()).settings.project_sections, undefined);
    await act({ op: "redo" });
    const draft = await state();
    await assert.rejects(act(open(broken)), { code: "E_UNSAVED" });

    // Another writer damaged this disposable fixture between editing and saving.
    const original = readFileSync(manifest);
    writeFileSync(manifest, "{interrupted");
    const failed = await job({ op: "save" }, "failed");
    assert.equal(readFileSync(manifest, "utf8"), "{interrupted");
    assert.equal(failed.dirty, true);
    assert.deepEqual(failed.scene, draft.scene);
    assert.deepEqual(failed.settings, draft.settings);
    writeFileSync(manifest, original);
    const committed = await job({ op: "save" });
    assert.equal(committed.revision, 1);
    const script = committed.script.source + "\n-- Project rule\n";
    saved = await job({ op: "script", expected_sha256: committed.script.sha256, source: script });
    bytes = readFileSync(manifest);
    assert.equal(saved.script.source, script);
    assert.equal(saved.script.origin, "project");
    assert.equal(saved.assets[0].source, source);
    assert.equal(saved.preset, "action.third_person.pbr");
    assert.equal(saved.parameters.movement_speed.value, 7);
    assert.equal(saved.parameters.damage.value, 17);
    assert.equal(saved.parameters.movement_mode.value, "arrows");
    assert.equal(saved.parameters.interaction_enabled.value, true);
    const instance = saved.scene.entities.find(e => e.id === entity);
    assert.equal(instance.prefab.role, "instance");
    assert.deepEqual(instance.components.mesh_renderer.color, color);
    assert.deepEqual(saved.settings.project_sections["studio.notes"], { version: 2, data: note });
    const disk = inspect();
    assert.deepEqual(saved.settings, disk.settings);
    assert.deepEqual(saved.modules.bindings, disk.bindings);
    assert.equal(saved.revision, disk.revision);
    await pause(api);
    await assert.rejects(act(open(broken)), { code: "E_BUSY" });
    checkpoint = (await job({ op: "quick_save" })).runtime;
    assert.equal(checkpoint.save.phase, "saved");
    await act({ op: "stop" });
    await api.until(s => s.mode === "stopped");
});

await runStudio(studio, external, [], async api => {
    const { act, state, bridge, job } = api;
    const start = await state();
    assert.equal(start.startup, true);
    assert.deepEqual(start.projects, []);
    compare(await job(open(manifest)));
    compare(await job(open(broken), "failed"));
    assert.equal(readFileSync(badFile, "utf8"), "{bad");
    await pause(api);
    const loaded = (await job({ op: "quick_load" })).runtime;
    assert.equal(loaded.save.phase, "loaded");
    assert.equal(loaded.tick, checkpoint.tick);
    assert.equal(loaded.player_hp, checkpoint.player_hp);
    await act({ op: "stop" });
    await api.until(s => s.mode === "stopped");

    const second = await job({ op: "create_project", name, preset: "action.top_down.toon",
        fields: {}, request_id: randomUUID(), target: "windows-x64" });
    assert.notEqual(second.project_id, saved.project_id);
    assert.equal(second.settings.project_sections?.["studio.notes"], undefined);
    assert.equal(second.history.can_undo, false);
    assert.equal(second.script.origin, "module");
    await assert.rejects(bridge({ op: "action", ...guard(start), command: { op: "undo" } }),
        { code: "E_STALE_CONTEXT" });
    compare(await job(open(project)));
    writeFileSync(join(root, "restored.json"), JSON.stringify(await state(), null, 2));

    // Use the inactive revision-zero fixture to model files written by older and newer editors.
    const other = join(external, name, "project.maha.json");
    const fixture = JSON.parse(readFileSync(other));
    const opaque = { version: 31, data: { links: [1, "unavailable"] } };
    fixture.settings.project_sections = {
        "studio.notes": { version: 3, data: note }, "future.module": opaque
    };
    const future = JSON.stringify(fixture);
    writeFileSync(other, future);
    compare(await job(open(other), "failed"));
    assert.equal(readFileSync(other, "utf8"), future);
    fixture.settings.project_sections["studio.notes"] = { version: 1, data: { note: note.text } };
    const legacy = JSON.stringify(fixture);
    writeFileSync(other, legacy);
    const migrated = await job(open(other));
    assert.equal(migrated.dirty, false);
    assert.deepEqual(migrated.settings.project_sections["studio.notes"], { version: 2, data: note });
    assert.equal(readFileSync(other, "utf8"), legacy);
    await act({ op: "profile", fields: { movement_speed: 8 } });
    await job({ op: "save" });
    assert.deepEqual(JSON.parse(readFileSync(other)).settings.project_sections,
        { "studio.notes": { version: 2, data: note }, "future.module": opaque });
    compare(await job(open(project)));
});
await runStudio(studio, external, ["--project", manifest], async ({ state }) => compare(await state()));
await runStudio(studio, workspace, ["--project", badFile], async ({ state }) => {
    const initial = await state();
    assert.equal(initial.startup, true);
    assert.ok(initial.diagnostics.some(event => event.code === "E_JSON"));
    assert.equal(readFileSync(badFile, "utf8"), "{bad");
    assert.deepEqual(initial.projects, [project]);
});
console.log("Project creation, save failure, restart, external connection, switching and checkpoint passed", saved.project_id);
