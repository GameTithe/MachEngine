import assert from "node:assert/strict";
import { spawn, spawnSync } from "node:child_process";
import { createHash, randomUUID } from "node:crypto";
import { once } from "node:events";
import { copyFileSync, cpSync, mkdtempSync, readFileSync, readdirSync, renameSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { editor } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

const studio = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const root = mkdtempSync(join(process.cwd(), "studio-assets-"));
const workspace = join(root, "Studio");
const assetId = "74000000-0000-4000-8000-000000000001";
const hash = file => createHash("sha256").update(readFileSync(file)).digest("hex");
const control = (s, key) => s.controls.find(c => c.id === "asset." + key);
console.log("MachStudio and CLI asset reimport evidence", root);

function invoke(expected, ...args) {
    const child = spawnSync(cli, [...args, "--json"], {
        windowsHide: true, encoding: "utf8", maxBuffer: 32 << 20, timeout: 60_000
    });
    if (child.error) throw child.error;
    const reply = JSON.parse(child.stdout);
    const detail = JSON.stringify({ args, stderr: child.stderr, diagnostics: reply.diagnostics });
    assert.equal(child.status, expected ? 1 : 0, detail);
    if (expected) assert.equal(reply.diagnostics[0].code, expected, detail);
    return reply.result;
}

function cache(project) {
    const dir = join(project, ".maha", "assets");
    const objects = join(dir, "objects");
    return {
        record: hash(join(dir, "records", assetId + ".json")),
        objects: Object.fromEntries(readdirSync(objects).map(key => [key, [
            hash(join(objects, key, "asset.json")), hash(join(objects, key, "textures.rgba"))
        ]]))
    };
}

async function scenario(style) {
    const project = join(workspace, style), reference = join(root, "CLI", style);
    const both = fn => [project, reference].map(fn);
    invoke(null, "project", "create", reference, "--preset", "action.third_person." + style);
    cpSync(reference, project, { recursive: true });
    const initial = invoke(null, "project", "inspect", "--project", reference);
    const session = randomUUID(), bridge = editor(session, 20_000);
    const child = spawn(studio, ["--hidden", "--reset-layout", "--workspace", workspace, "--project", project,
        "--pipe", session, ...(process.env.MAHA_STUDIO_DEBUG ? ["--gpu-debug"] : [])],
        { windowsHide: true, stdio: ["pipe", "inherit", "inherit"] });
    const closed = once(child, "exit");
    const state = () => bridge({ op: "state" });
    const act = async command => bridge({ op: "action", ...guard(await state()), command });
    const evidence = [];

    async function until(ok) {
        const deadline = Date.now() + 60_000;
        let s;
        while (Date.now() < deadline) {
            assert.equal(child.exitCode, null, "MachStudio exited");
            try {
                s = await state();
                if (ok(s)) return s;
            } catch (e) {
                if (s || e.code !== "E_STUDIO_UNAVAILABLE") throw e;
            }
            await delay(75);
        }
        throw Error(JSON.stringify({ job: s?.job, diagnostics: s?.diagnostics, assets: s?.assets }));
    }

    async function job(command, error) {
        const started = await act(command);
        assert.equal(started.status, "accepted");
        const s = await until(s => s.job.id === started.job && !s.busy);
        assert.equal(s.job.status, error ? "failed" : "succeeded", JSON.stringify(s.job));
        if (error) assert.equal(s.job.code, error, JSON.stringify(s.job));
        return s;
    }

    async function options() {
        const panel = await until(s => control(s, "reimport.options")?.enabled);
        await act(control(panel, "reimport.options").command);
        const s = await until(s => control(s, "apply")?.enabled && control(s, "close")?.enabled);
        const item = s.assets[0];
        for (const key of ["source", "variants", "style", "target"]) {
            assert.ok(control(s, key)?.enabled, key);
            assert.equal(control(s, key).value, item[key], key);
        }
        assert.deepEqual(control(s, "apply").command, { op: "asset_reimport", asset_id: assetId, expected_key: item.key });
        return s;
    }

    function compare(s, reason = "") {
        assert.equal(s.project_id, initial.project_id);
        assert.equal(s.revision, 0);
        assert.equal(s.dirty, false);
        assert.equal(s.renderer.errors, 0);
        assert.equal(s.renderer.software, process.env.MAHA_TEST_WARP === "1");
        for (const listing of both(path => invoke(null, "asset", "list", "--project", path))) {
            assert.equal(listing.revision, s.revision);
            assert.deepEqual(listing.assets, s.assets);
        }
        assert.equal(s.assets.length, 1);
        const asset = s.assets[0];
        assert.equal(asset.asset_id, assetId);
        assert.equal(asset.stale, Boolean(reason));
        assert.equal(asset.reason, reason);
        const actual = cache(project);
        assert.deepEqual(actual, cache(reference));
        assert.deepEqual(actual.objects[asset.key], [asset.asset_sha256, asset.pixels_sha256]);
        evidence.push({ job: s.job, asset, cache: actual, frames: s.renderer.submitted_frames });
        writeFileSync(join(root, style + ".json"), JSON.stringify(evidence, null, 2));
        return asset;
    }

    const refresh = async reason => compare(await job({ op: "refresh" }), reason);
    function cliImport(path, key, fields, error) {
        const args = Object.entries(fields).flatMap(([name, value]) =>
            value === null ? ["--clear-variants"] : ["--" + name, value]);
        return invoke(error, "asset", "reimport", "--project", path, "--id", assetId, "--expected-key", key,
            "--expected-revision", "0", ...args);
    }

    async function reimport(fields, error) {
        const s = await options();
        const current = s.assets[0];
        const before = both(cache);
        const result = cliImport(reference, current.key, fields, error);
        const done = await job({ ...control(s, "apply").command, ...fields }, error);
        if (error) {
            assert.deepEqual(both(cache), before, "A rejected candidate changed the ready record or object store");
            await act(control(await until(s => control(s, "close")?.enabled), "close").command);
        }
        const asset = compare(done, error ? current.reason : "");
        if (!error) assert.equal(asset.key, result.key);
        return asset;
    }

    try {
        const start = await until(s => s.panels.assets.visible && s.renderer.skinned_draws > 0 && s.renderer.submitted_frames > 4);
        const seed = compare(start);
        const opened = await options();
        const screenshot = await bridge({ op: "screenshot" });
        writeFileSync(join(root, style + "-options.png"), Buffer.from(screenshot.data, "base64"));
        await act(control(opened, "close").command);
        assert.equal(seed.style, "toon");
        if (style === "pbr") {
            const cleared = await reimport({ style: "pbr", variants: null });
            assert.equal(cleared.style, "pbr");
            assert.equal(cleared.variants, "");
            assert.notEqual(cleared.key, seed.key);
            const restored = await reimport({ style: "toon", variants: seed.variants });
            assert.deepEqual(restored, seed);
        } else {
            const source = "assets/arena/원본 이동.gltf";
            both(dir => renameSync(join(dir, seed.source), join(dir, source)));
            const moved = await reimport({ source });
            assert.equal(moved.key, seed.key);
            assert.equal(moved.source, source);
            const mesh = JSON.parse(readFileSync(join(project, source)));
            mesh.materials[0].pbrMetallicRoughness.baseColorFactor[0] = 0.25;
            const valid = JSON.stringify(mesh);
            both(dir => writeFileSync(join(dir, source), valid));
            await refresh("source");
            const edited = await reimport({});
            assert.notEqual(edited.key, moved.key);
            assert.notEqual(edited.source_sha256, moved.source_sha256);
            assert.equal(edited.settings_sha256, moved.settings_sha256);

            const variants = "assets/arena/edited.variants.json";
            const settings = JSON.parse(readFileSync(join(project, seed.variants)));
            settings.materials[0].toon.bands[0] = 0.2;
            both(dir => writeFileSync(join(dir, variants), JSON.stringify(settings)));
            const changed = await reimport({ variants });
            assert.equal(changed.variants, variants);
            assert.equal(changed.source_sha256, edited.source_sha256);
            assert.notEqual(changed.settings_sha256, edited.settings_sha256);
            assert.notEqual(changed.key, edited.key);
            settings.materials[0].toon.bands[0] = 0.35;
            both(dir => writeFileSync(join(dir, variants), JSON.stringify(settings)));
            await refresh("settings");
            const recooked = await reimport({});
            assert.notEqual(recooked.key, changed.key);
            assert.equal(recooked.source_sha256, changed.source_sha256);
            const target = await reimport({ target: "windows-x64-shipping" });
            assert.equal(target.target, "windows-x64-shipping");
            assert.notEqual(target.key, recooked.key);
            await reimport({ style: "pbr", variants: null }, "E_RENDER_TOON_MATERIAL");
            await reimport({ source: "../outside.gltf" }, "E_ASSET_PATH");
            delete mesh.animations;
            for (const [bad, code] of [["{", "E_ASSET_FORMAT"], [JSON.stringify(mesh), "E_ANIMATION_DATA"]]) {
                both(dir => writeFileSync(join(dir, source), bad));
                await refresh("source");
                await reimport({}, code);
            }
            both(dir => writeFileSync(join(dir, source), valid));
            assert.deepEqual(await refresh(), target);

            // An external relink can leave both revision and content key unchanged.
            for (const [field, other] of [["source", "assets/arena/relinked.gltf"], ["variants", "assets/arena/relinked.json"]]) {
                const panel = await options();
                const previous = panel.assets[0][field];
                both(dir => {
                    copyFileSync(join(dir, previous), join(dir, other));
                    assert.equal(cliImport(dir, target.key, { [field]: other }).key, target.key);
                });
                const external = both(cache);
                await job({ ...control(panel, "apply").command, [field]: previous }, "E_STALE_ASSET");
                assert.deepEqual(both(cache), external);
                assert.equal((await refresh())[field], other);
            }
        }
        const latest = await state();
        assert.ok(latest.renderer.submitted_frames > start.renderer.submitted_frames);
        assert.ok(latest.renderer.skinned_draws > start.renderer.skinned_draws);
        for (const final of both(dir => invoke(null, "project", "inspect", "--project", dir))) {
            assert.equal(final.revision, initial.revision);
            assert.deepEqual(final.scene, initial.scene);
            assert.deepEqual(final.settings, initial.settings);
        }
        child.stdin.write("q");
        const [exit] = await Promise.race([closed, delay(10_000, [null], { ref: false })]);
        assert.equal(exit, 0, "Studio failed to close cleanly");
        console.log(style, "asset parity passed", evidence.length, "comparisons");
    } finally {
        if (child.exitCode === null) child.kill();
    }
}

await scenario("toon");
await scenario("pbr");
