import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { createHash, randomUUID } from "node:crypto";
import { mkdtempSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";

const cli = resolve(process.argv[2]);
const root = mkdtempSync(join(process.cwd(), "studio-verification-"));
const project = join(root, "Arena");
const receiptPath = join(project, ".maha", "build.json");
const profile = "action.third_person.toon";
console.log("Studio verification evidence", root);

function run(...args) {
    const child = spawnSync(cli, [...args, "--json"], {
        encoding: "utf8", windowsHide: true, maxBuffer: 32 << 20, timeout: 600_000
    });
    if (child.error) throw child.error;
    assert.equal(child.status, 0, JSON.stringify({ args, stderr: child.stderr, stdout: child.stdout }));
    return JSON.parse(child.stdout).result;
}

const inspect = () => run("project", "inspect", "--project", project);
const pending = (reason) => assert.deepEqual(inspect().verification, { verified: false }, reason);
const headless = (...args) => run("run", "--project", project, "--headless", "--ticks", "2", ...args);
const sha256 = bytes => createHash("sha256").update(bytes).digest("hex");
const json = path => JSON.parse(readFileSync(path));

function checkVerified(receipt, player) {
    const state = inspect();
    const proof = state.verification;
    assert.equal(player.gpu.software_adapter, false);
    assert.equal(player.gpu.errors, 0);
    assert.equal(player.gpu.submitted_frames, 2);
    assert.ok(player.gpu.shared_scene.visible_mesh_draws > 0 && player.gpu.adapter);
    assert.equal(proof.verified, true);
    assert.deepEqual(proof, player.verification);
    assert.equal(proof.profile, state.preset);
    assert.equal(proof.project_id, state.project_id);
    assert.equal(proof.target, state.target);
    assert.equal(proof.revision, state.revision);
    for (const key of ["build_id", "engine_build_id", "lock_sha256"]) assert.equal(proof[key], receipt[key], key);
    for (const key of ["adapter", "submitted_frames", "software_adapter", "errors"])
        assert.equal(proof[key], player.gpu[key], key);
    assert.equal(resolve(player.run_log), join(dirname(receipt.build_lock), "run-" + proof.run_id + ".json"));
    console.log("Hardware Player verified", proof.build_id, proof.adapter, proof.submitted_frames);
    return proof;
}

function withFile(path, bytes, check) {
    const original = readFileSync(path);
    try {
        writeFileSync(path, bytes);
        check();
    } finally {
        writeFileSync(path, original);
    }
}

run("project", "create", project, "--preset", profile);
pending("New project");
const receipt = run("build", "--project", project);
const build = dirname(receipt.build_lock);
pending("Compilation alone");
const simulation = headless();
assert.equal(simulation.gpu, undefined);
assert.equal(simulation.verification.verified, false);
pending("Simulation without frames");
const warp = headless("--software-dx12");
assert.equal(warp.gpu.software_adapter, true);
assert.equal(warp.verification.verified, false);
pending("Software DX12");

const frame = join(root, "frame.bmp");
const player = headless("--capture", frame);
assert.ok(statSync(frame).size > 54);
const proof = checkVerified(receipt, player);
const record = join(build, "verification.json");
const session = join(build, "session-" + proof.run_id + ".json");
const stored = json(record);
for (const file of [record, session, player.run_log, receiptPath, receipt.build_lock, join(build, "selected.lock.json")])
    withFile(file, "{", () => pending(file));
for (const delta of [{ target: "other" }, { engine_build_id: "0".repeat(64) }, { run_id: "../outside" }])
    withFile(record, JSON.stringify({ ...stored, verification: { ...proof, ...delta } }), () => pending(JSON.stringify(delta)));
withFile(receiptPath, JSON.stringify({ ...receipt, studio_player_version: 0 }), () => pending("Old Player version"));

// A checksum alone must never turn a failed or unrelated report into evidence.
for (const mutate of [
    r => { r.gpu.software_adapter = true; },
    r => { r.gpu.adapter = ""; },
    r => { r.gpu.errors = 1; },
    r => { r.gpu.submitted_frames = 0; },
    r => { r.gpu.shared_scene.visible_mesh_draws = 0; },
    r => { r.camera.provider = "maha.camera.first_person"; },
    r => { r.render_style.provider = "maha.render.pbr"; },
    r => { r.state.project_revision++; },
    r => { r.registered_modules.pop(); }
]) {
    const report = json(player.run_log);
    mutate(report);
    const bytes = JSON.stringify(report);
    const changed = { ...stored, run_sha256: sha256(bytes) };
    withFile(player.run_log, bytes, () => withFile(record, JSON.stringify(changed), () => pending(String(mutate))));
}
const scene = join(project, "primitive.scene.json");
withFile(scene, readFileSync(scene, "utf8") + "\n", () => pending("Scene changed outside the journal"));
const manifest = join(project, "project.maha.json");
withFile(manifest, JSON.stringify({ ...json(manifest), project_id: randomUUID() }), () => pending("Different project"));
assert.deepEqual(inspect().verification, proof);

const plan = join(root, "distance.plan.json");
run("profile", "plan", "--project", project, "--set", "camera_distance=6.25", "--output-plan", plan);
const applied = run("change", "apply", "--project", project, "--plan", plan,
    "--request-id", randomUUID(), "--expected-revision", "0");
const next = checkVerified(applied.build, applied.player);
assert.equal(next.revision, 1);
assert.notEqual(next.build_id, proof.build_id);
assert.notEqual(next.lock_sha256, proof.lock_sha256);
withFile(receiptPath, JSON.stringify(receipt), () => pending("Previous receipt"));
withFile(join(project, "modules.lock.json"), readFileSync(join(build, "selected.lock.json")), () => pending("Old published lock"));
withFile(join(dirname(applied.build.build_lock), "verification.json"), readFileSync(record), () => pending("Old evidence"));
assert.deepEqual(inspect().verification, next);
console.log("Restart, DX12 hardware, damage, stale revision and candidate publication passed");
