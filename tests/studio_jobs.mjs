import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { mkdtempSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { createConnection } from "node:net";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { editor, pipeName } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

const studio = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const root = mkdtempSync(join(process.cwd(),"studio-jobs-"));
const workspace = join(root,"projects");
const name = "작업 재연결", project = join(workspace, name);
const manifest = () => readFileSync(join(project,"project.maha.json"));
const inspect = () => JSON.parse(execFileSync(cli, ["project","inspect","--project",project,"--json"],
    { windowsHide:true, encoding:"utf8", maxBuffer:32 << 20 })).result;
const save = (file, value) => writeFileSync(join(root, file + ".json"), JSON.stringify(value,null,2));
console.log("Studio jobs evidence",root);

async function run(args, test) {
    const session = randomUUID();
    const child = spawn(studio, ["--hidden","--workspace",workspace,"--pipe",session,...args,
        ...(process.env.MAHA_STUDIO_DEBUG ? ["--gpu-debug"] : [])],
        { windowsHide:true, stdio:["pipe","inherit","inherit"] });
    const closed = once(child,"exit");
    const bridge = editor(session,30_000);
    const state = () => bridge({op:"state"});
    const until = async (ok, timeout=40_000) => {
        const deadline = Date.now() + timeout;
        let current;
        while (Date.now() < deadline) {
            assert.equal(child.exitCode,null,"Studio exited");
            try {
                current = await state();
                if (ok(current)) return current;
            } catch (error) {
                if (current || error.code !== "E_STUDIO_UNAVAILABLE") throw error;
            }
            await delay(65);
        }
        throw Error(JSON.stringify({mode:current?.mode,job:current?.job,events:current?.diagnostics}));
    };
    const act = async command => bridge({op:"action", ...guard(await state()),command});
    try {
        await until(s => s.renderer.submitted_frames >= 3);
        await test({session,bridge,state,until,act});
        child.stdin.write("q");
        const [status] = await Promise.race([closed,delay(10_000,[null],{ref:false})]);
        assert.equal(status,0,"Studio shutdown or GPU validation failure");
    } finally {
        if (child.exitCode === null) child.kill();
    }
}

let proof;
await run([],async ({session,bridge,state,until,act}) => {
    const start = await state();
    const id = randomUUID();
    const command = {op:"create_project",request_id:id,name,preset:"action.third_person.toon",
        target:"windows-x64",fields:{camera_distance:5.5}};
    const request = {op:"action",...guard(start),command};
    const job = id => editor(session)({op:"job",id});
    await assert.rejects(job(id),{code:"E_JOB_NOT_FOUND"});
    for (const [change, code] of [
        [{name:"../Other"},"E_PROJECT_CREATE"], [{name:"COM1"},"E_PROJECT_CREATE"],
        [{name:"Arena"},"E_PROJECT_CREATE"], [{target:"android"},"E_TARGET"],
        [{request_id:""},"E_ARGUMENT"], [{preset:"../unsafe"},"E_PROFILE"],
    ]) await assert.rejects(bridge({...request, command:{...command,...change}}),{code});
    assert.deepEqual(readdirSync(workspace),["Arena"]);

    // Drop this client's connection without consuming the acknowledgment. Recover using the UUID alone.
    const socket = createConnection(pipeName(session));
    await once(socket,"connect");
    await new Promise((resolve,reject) => socket.write(JSON.stringify(request)+"\n",e=>e ? reject(e) : resolve()));
    socket.destroy();
    const created = await until(s=>s.job.id === id && !s.busy);
    assert.equal((await job(id)).status,"succeeded");
    assert.equal(created.project,name);
    assert.equal(created.parameters.camera_distance.value,5.5);
    assert.equal(created.verification.verified,false);
    const original = manifest();
    const replay = await bridge(request);
    assert.ok(replay.replayed && replay.job === id);
    await assert.rejects(bridge({...request,command:{...command,name:"다른 프로젝트"}}),{code:"E_REQUEST_CONFLICT"});
    assert.deepEqual(readdirSync(workspace).sort(),["Arena",name].sort());
    assert.deepEqual(manifest(),original);

    await act({op:"profile",fields:{movement_speed:6.25}});
    await assert.rejects(act({...command,request_id:randomUUID(),name:"Other"}),{code:"E_UNSAVED"});
    const play = await act({op:"play"});
    const building = await until(s=>s.job.id === play.job && s.controls.some(c=>c.id === "cancel_job" && c.enabled));
    assert.equal((await job(play.job)).cancellable,true);
    await assert.rejects(act({op:"cancel_job",id}),{code:"E_JOB_NOT_CANCELLABLE"});
    await act(building.controls.find(c=>c.id === "cancel_job").command);
    const cancelled = await until(s=>!s.busy,600_000);
    save("cancelled",cancelled);
    assert.equal(cancelled.mode,"stopped");
    assert.ok(cancelled.dirty && cancelled.parameters.movement_speed.value === 6.25);
    assert.equal(cancelled.job.status,"cancelled");
    assert.equal(cancelled.job.cancellable,false);
    assert.equal(cancelled.verification.verified,false);
    assert.deepEqual(manifest(),original);
    assert.equal(inspect().build,null);
    await assert.rejects(act({op:"cancel_job",id:play.job}),{code:"E_JOB_NOT_CANCELLABLE"});
    assert.equal((await job(id)).status,"succeeded");
    assert.equal((await bridge(request)).replayed,true);
    assert.equal((await state()).job.id,play.job);

    await act({op:"undo"});
    await act({op:"play"});
    const live = await until(s=>s.mode === "playing" && s.runtime.tick > 3 && s.verification.verified,600_000);
    assert.equal(live.verification.source,"live");
    assert.equal(live.verification.adapter,live.runtime.gpu.adapter);
    assert.equal(live.verification.build_id,live.build.build_id);
    assert.equal(live.runtime.gpu.errors,0);
    assert.equal(live.runtime.gpu.software_adapter,false);
    save("live",live);
    await act({op:"pause"});
    const paused = await until(s=>s.mode === "paused");
    const change = await act({op:"profile",fields:{movement_speed:8}});
    assert.equal((await job(change.job)).cancellable,true);
    await act({op:"cancel_job",id:change.job});
    const restored = await until(s=>!s.busy,600_000);
    assert.equal(restored.job.status,"cancelled");
    assert.equal(restored.mode,"paused");
    assert.equal(restored.runtime.pid,paused.runtime.pid);
    assert.equal(restored.runtime.tick,paused.runtime.tick);
    assert.equal(restored.parameters.movement_speed.value,paused.parameters.movement_speed.value);
    assert.equal(restored.verification.build_id,live.verification.build_id);
    assert.deepEqual(manifest(),original);
    save("cancelled-reload",restored);
    await act({op:"stop"});
    const stopped = await until(s=>s.mode === "stopped");
    save("stopped",stopped);
    proof = inspect().verification;
    assert.equal(proof.verified,true);
    assert.deepEqual(stopped.verification,{...proof,source:"recorded"});
    assert.equal((await job(play.job)).status,"cancelled");
    assert.equal(stopped.renderer.errors,0);
});

await run(["--project",project],async ({state,act}) => {
    const reopened = await state();
    save("reopened",reopened);
    assert.deepEqual(reopened.verification,{...proof,source:"recorded"});
    await act({op:"profile",fields:{movement_speed:7}});
    assert.equal((await state()).verification.verified,false);
    await act({op:"undo"});
    assert.deepEqual((await state()).verification,reopened.verification);
    assert.equal((await state()).renderer.errors,0);
});
console.log("Job replay, cancellation, live and persisted DX12 verification passed",proof.adapter,proof.submitted_frames);
