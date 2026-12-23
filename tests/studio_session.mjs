import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { setTimeout as delay } from "node:timers/promises";
import { editor } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

export async function runStudio(studio, workspace, args, test) {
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
        const job = async (command, expected = "succeeded") => {
            const pending = await act(command);
            assert.equal(pending.status, "accepted");
            const s = await until(s => s.job.id === pending.job && !s.busy, 600_000);
            assert.equal(s.job.status, expected, JSON.stringify(s.job));
            return s;
        };
        await test({session,bridge,state,until,act,job});
        child.stdin.write("q");
        const [status] = await Promise.race([closed,delay(10_000,[null],{ref:false})]);
        assert.equal(status,0,"Studio shutdown or GPU validation failure");
    } finally {
        if (child.exitCode === null) child.kill();
    }
}
