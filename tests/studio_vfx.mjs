import assert from "node:assert/strict";
import { spawn, execFileSync } from "node:child_process";
import { once } from "node:events";
import { cpSync, mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { randomUUID } from "node:crypto";
import { basename, dirname, join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { editor } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

// Opt-in Windows hardware check using the local SDK, without a model or a user project.
const bin = resolve(process.argv[2] ?? "out/build/windows-development/Release");
const cli = join(bin, "maha.exe");
const python = join(process.env.MAHA_AETHERFX_ROOT || join(process.env.USERPROFILE, "MachAI/AetherFX"),
    ".venv/Scripts/python.exe");
const workspace = mkdtempSync(resolve("out/vfx-integration-"));
const project = join(workspace, "이펙트 테스트");
const run = (exe, ...args) => execFileSync(exe, args, { encoding:"utf8", windowsHide:true, timeout:600_000, maxBuffer:32<<20 });
const tool = (...args) => run(python, "-E", "-s", "-X", "utf8", "tools/vfx/pipeline.py", "--project", project, ...args);
const session = randomUUID();
const bridge = editor(session, 30_000);
const state = () => bridge({ op:"state" });
const action = async command => bridge({ op:"action", ...guard(await state()), command });

console.log("Studio VFX evidence", workspace);
run(cli, "project", "create", project, "--preset", "action.third_person.toon");
const child = spawn(join(bin, "MachStudio.exe"), ["--hidden", "--workspace", workspace, "--project", project,
    "--pipe", session, "--gpu-debug"], { windowsHide:true, stdio:["pipe","inherit","inherit"] });
const closed = once(child, "exit");

async function until(predicate, seconds = 60) {
    const deadline = Date.now() + seconds * 1000;
    let s;
    do {
        assert.equal(child.exitCode, null);
        try {
            s = await state();
            if (predicate(s)) return s;
            if (s.mode === "error" || s.job?.status === "failed")
                throw Error(JSON.stringify({job:s.job, diagnostics:s.diagnostics}));
        } catch (e) {
            if (e.code !== "E_STUDIO_UNAVAILABLE" || s) throw e;
        }
        await delay(150);
    } while (Date.now() < deadline);
    throw Error(JSON.stringify({ mode:s?.mode, job:s?.job, diagnostics:s?.diagnostics }));
}

async function screenshot(name) {
    const png = await bridge({op:"screenshot"});
    assert.equal(png.mimeType, "image/png");
    writeFileSync(join(workspace, name + ".png"), Buffer.from(png.data, "base64"));
}

try {
    await until(s => s.panels.scene.visible && s.renderer.submitted_frames > 4);
    await action({op:"panel", panel:"vfx", visible:true});
    await until(s => s.controls.some(c => c.id === "vfx.open" && c.enabled));
    run(python, "-E", "-s", "-X", "utf8", "tools/vfx/studio.py", "--project", project, "--smoke");
    for (const [sample, trigger] of [["fire_aoe","startup"], ["sword_strike","hit"],
            ["lightning_strike","attack_started"], ["frost_nova","death"]]) {
        tool("publish", "--example", sample, "--id", sample, "--trigger", trigger, "--approve",
            "--scale", "0.55", "--offset", trigger === "startup" ? "1" : "0", "0", "0", ...(trigger === "startup" ? ["--loop"] : []));
    }
    await action({op:"refresh"});
    await until(s => !s.busy && s.vfx.length === 4 && s.controls.some(c => c.id === "vfx.bindings" && c.value.length === 4));
    await screenshot("panel");
    await action({op:"play"});
    await until(s => s.mode === "playing" && s.runtime.tick >= 42, 900);
    await action({op:"pause"});
    const paused = await until(s => s.mode === "paused" && !s.busy);
    await screenshot("game");
    await action({op:"step"});
    await until(s => s.runtime.tick === paused.runtime.tick + 1);
    await action({op:"stop"});
    await until(s => s.mode === "stopped");
    child.stdin.write("q");
    const [status] = await Promise.race([closed, delay(15_000, [null], {ref:false})]);
    assert.equal(status, 0, "Editor did not exit cleanly");
    const receipt = JSON.parse(readFileSync(join(project, ".maha/build.json")));
    assert.ok(receipt.aetherfx["libaetherfx.dll"]);
    const capture = join(workspace, "game.bmp");
    const report = JSON.parse(run(cli, "run", "--project", project, "--headless", "--ticks", "48",
        "--gpu-debug", "--capture", capture)).result;
    writeFileSync(join(workspace, "player.json"), JSON.stringify(report, null, 2));
    assert.equal(report.gpu.errors, 0);
    assert.ok(report.vfx.vertices > 0 && report.vfx.batches > 0 && report.vfx.started.fire_aoe === 1);
    const folder = dirname(report.run_log);
    const sessionPath = join(folder, basename(report.run_log).replace(/^run-/, "session-"));
    const request = JSON.parse(readFileSync(sessionPath, "utf8"));
    const tape = [{tick:1,key:"W",down:true}, {tick:17,key:"W",down:false}];
    for (let tick = 20; tick <= 320; tick += 22) {
        tape.push({tick,key:"LEFT",down:true,viewport_uv:[.5,.5]},
                  {tick:tick + 1,key:"LEFT",down:false,viewport_uv:[.5,.5]});
    }
    tape.push({tick:600,key:"R",down:true});
    request.ticks = 601;
    request.arena.replays = [tape];
    delete request.capture;
    delete request.gpu_debug;
    const replay = join(workspace, "replay.json");
    writeFileSync(replay, JSON.stringify(request));
    const events = JSON.parse(run(receipt.artifact, join(folder, "selected.lock.json"), replay));
    const round = events.arena.completed[0].combat.events;
    for (const [id, kind] of [["lightning_strike","attack_started"], ["sword_strike","hit"], ["frost_nova","death"]]) {
        const count = round.filter(event => event.kind === kind).length;
        assert.ok(count > 0);
        assert.equal(events.vfx.started[id], count);
    }
    assert.equal(events.vfx.started.fire_aoe, 2);
    assert.equal(events.vfx.active, 1);
    assert.equal(events.vfx.dropped, 0);
    // Keep the playable fixture intact while checking edited assets and a stale Player.
    const changed = join(workspace, "변경된 복사본");
    cpSync(project, changed, {recursive:true});
    const manifestPath = join(changed, "assets/vfx/manifest.json");
    const manifest = JSON.parse(readFileSync(manifestPath, "utf8"));
    function rejects(code) {
        assert.throws(() => run(cli, "run", "--project", changed, "--headless", "--ticks", "2"),
            error => JSON.parse(error.stdout).diagnostics.some(diagnostic => diagnostic.code === code));
    }
    writeFileSync(join(dirname(manifestPath), manifest.effects[0].sha256 + ".json"), "{}");
    rejects("E_VFX_ASSET");
    for (const entry of manifest.effects) entry.enabled = false;
    writeFileSync(manifestPath, JSON.stringify(manifest));
    rejects("E_BUILD_STALE");
    console.log("Studio VFX passed", report.gpu.adapter, report.vfx, events.vfx.started);
} finally {
    if (child.exitCode === null) child.kill();
}
