import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtemp, readFile, realpath } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { requestChange } from "./index.ts";
import { object } from "./protocol.ts";

test("offline proposal drives a native arena build, DX12 verification, restart and CLI replay", async t => {
    const out = join(import.meta.dirname, "../../out");
    const cli = await realpath(process.env.MAHA_CLI ?? join(out, "build/windows-build-test/Debug/maha.exe"));
    const project = await mkdtemp(join(out, "agent-native-"));
    t.diagnostic("Offline provider fixture. Native evidence: " + project);
    // The replay must never fall through to a live model if journal lookup regresses.
    const invoke = (...args: string[]) => JSON.parse(execFileSync(cli, [...args, "--json"], {
        encoding: "utf8", windowsHide: true, env: { ...process.env, MAHA_CODEX_EXECUTABLE: join(project, "absent.exe") },
    }));
    const source = "action.third_person.pbr";
    const target = "action.top_down.toon";
    assert.equal(invoke("project", "create", project, "--preset", source).status, "succeeded");
    const softwareDx12 = process.env.MAHA_TEST_HARDWARE !== "1";
    const options = {
        cli, project, requestId: "native-fixture", prompt: "탑다운 툰으로 바꾸고 공격력을 23으로 설정해 줘",
        expectedRevision: 0, softwareDx12, signal: AbortSignal.timeout(480_000),
    };
    const result = await requestChange(options, undefined, undefined, async ({ taskId, context }) => {
        assert.equal(context.preset, source);
        assert.ok(context.presets.includes(target));
        return {
            change: { operation: "configure_action", preset: target, damage: 23 },
            evidence: { provider: "codex", auth: "chatgpt", model: "offline-fixture", task_id: taskId,
                thread_id: "offline-fixture", attempts: 0, elapsed_ms: 0, usage: { input_tokens: 0, output_tokens: 0 } },
        };
    });
    assert.equal(result.status, "succeeded", JSON.stringify(result));
    assert.equal(result.revision, 1);
    assert.ok(object(result.after) && object(result.candidate));
    assert.equal(result.after.preset, target);
    assert.equal(result.after.damage, 23);
    assert.equal(result.candidate.engine_build_id, result.after.engine_build_id);
    assert.notEqual(result.candidate.run_log, result.after.run_log);
    const active = JSON.parse(await readFile(join(project, "project.maha.json"), "utf8"));
    assert.equal(active.preset.id, target);
    assert.equal(active.settings.combat.rules.damage, 23);
    const replay = invoke("ask", options.prompt, "--request-id", options.requestId,
        "--project", project, "--expected-revision", "0", ...(softwareDx12 ? ["--software-dx12"] : []));
    assert.equal(replay.project_revision, 1);
    assert.deepEqual(replay.result.after, result.after);
    t.diagnostic(JSON.stringify(result.after));

    const damageOnly = await requestChange({ ...options, prompt: "공격력을 18로 바꿔 줘",
        expectedRevision: 1, requestId: "native-fixture-damage" }, undefined, undefined, async ({ taskId, context }) => {
        assert.equal(context.preset, target);
        assert.equal(context.damage.value, 23);
        return {
            change: { operation: "configure_action", preset: null, damage: 18 },
            evidence: { provider: "codex", auth: "chatgpt", model: "offline-fixture", task_id: taskId,
                thread_id: "offline-fixture", attempts: 0, elapsed_ms: 0, usage: { input_tokens: 0, output_tokens: 0 } },
        };
    });
    assert.equal(damageOnly.status, "succeeded", JSON.stringify(damageOnly));
    assert.equal(damageOnly.revision, 2);
    assert.ok(object(damageOnly.after) && object(damageOnly.diff));
    assert.equal(damageOnly.after.preset, target);
    assert.equal(damageOnly.after.damage, 18);
    assert.deepEqual(damageOnly.diff.binding_changes, []);
    assert.deepEqual(damageOnly.diff.added_modules, []);
    assert.deepEqual(damageOnly.diff.removed_modules, []);
    t.diagnostic(JSON.stringify(damageOnly.after));
});
