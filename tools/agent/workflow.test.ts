import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdir, mkdtemp, readFile, realpath, rm, symlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test, type TestContext } from "node:test";
import { requestChange, watchCancellation } from "./index.ts";

const cube = "10000000-0000-4000-8000-000000000001";
const sourceSecret = "private-profile-setting";
const preset = "foundation.primitive";
const requestId = "workflow-1";
const hash = (value: string | Buffer) => createHash("sha256").update(value).digest("hex");
const apiHash = hash("sample-api");
const engineHash = hash("sample-engine");
const rootProfile = {
    preset: { id: preset },
    settings: { movement_speed: 1, other: sourceSecret },
    modules: [{ id: "maha.world", version: "0.1.0" }],
};
type Fault = "unsupported" | "candidate" | "restart" | "cancel" | "edit" | "profile" | "api" |
    "plan" | "proposal" | "lost-ack" | "rollback-lost-ack";

async function fixture(t: TestContext, fault?: Fault) {
    const temporaryRoot = await realpath(tmpdir());
    const project = await mkdtemp(join(temporaryRoot, "maha-workflow-"));
    t.after(async () => {
        const resolved = await realpath(project);
        if (resolved === project && dirname(resolved) === temporaryRoot) await rm(project, { force: true, recursive: true });
    });
    const profilePath = join(project, "project.maha.json");
    const statePath = join(project, ".maha", "revision.json");
    const cli = process.execPath;
    const stop = new AbortController();
    const profile = fault === "profile" ? { ...rootProfile, preset: { id: "foundation.lifecycle" } } : rootProfile;
    const originalText = JSON.stringify(profile, null, 2) + "\n";
    await writeFile(profilePath, originalText);
    let revision = 0;
    const requests: string[] = [];
    const commands: string[] = [];
    const receipts: Record<string, unknown> = {};

    const execute: NonNullable<Parameters<typeof requestChange>[1]> = async (_, __, signal, args) => {
        signal.throwIfAborted();
        const cmd = args[0];
        commands.push(cmd);
        const readOption = (flag: string) => args[args.indexOf(flag) + 1];
        if (cmd === "project") {
            return { result: { project_profile: profile.preset.id, modules: profile.modules,
                diagnostics: ["private-engine-diagnostic"] }, project_revision: revision };
        }
        if (cmd === "profile") {
            const base = await readFile(profilePath);
            const candidate = JSON.parse(await readFile(readOption("--candidate"), "utf8"));
            const result = {
                candidate, status: "ready", base_revision: revision, base_profile: preset, target_profile: preset,
                plan_sha256: hash(candidate.settings.movement_speed + ":" + revision),
                candidate_profile_sha256: hash(JSON.stringify(candidate)), base_profile_sha256: hash(base),
                base_lock_sha256: revision ? hash("lock" + revision) : null, base_scene_sha256: null,
                candidate_lock_sha256: hash("lock" + (revision + 1)),
                minimum_reload_class_at_phase2: "session", added_modules: fault === "plan" ? ["maha.other"] : [],
                removed_modules: [], binding_changes: [],
            };
            await writeFile(readOption("--output-plan"), JSON.stringify(result));
            return { result, project_revision: revision };
        }
        if (cmd === "change") {
            const plan = JSON.parse(await readFile(readOption("--plan"), "utf8"));
            const id = readOption("--request-id");
            assert.equal(plan.base_revision, revision);
            assert.equal(plan.base_profile_sha256, hash(await readFile(profilePath)));
            requests.push(id);
            const applied = JSON.stringify(plan.candidate);
            await writeFile(profilePath, applied);
            ++revision;
            await writeFile(join(project, "modules.lock.json"), "lock" + revision);
            const reply = { request_id: id, status: "committed", revision, plan_sha256: plan.plan_sha256,
                project_sha256: hash(applied), lock_sha256: plan.candidate_lock_sha256 };
            receipts[id] = { payload_sha256: plan.plan_sha256, reply };
            await writeFile(statePath, JSON.stringify({ schema_version: 1, revision, requests: receipts }));
            if (fault === "cancel" && revision === 1) stop.abort();
            if ((fault === "lost-ack" && revision === 1) || (fault === "rollback-lost-ack" && revision === 2)) {
                throw new Error("private-native-acknowledgment");
            }
            return { result: reply, project_revision: revision };
        }
        assert.equal(cmd, "run");
        assert.equal(readOption("--ticks"), "60");
        const preview = args.includes("--candidate");
        if (preview && fault === "candidate") throw new Error("private-candidate-engine-error");
        if (revision === 1 && (fault === "restart" || fault === "rollback-lost-ack")) {
            throw new Error("private-restart-diagnostic");
        }
        if (revision === 1 && fault === "edit") {
            await writeFile(profilePath, JSON.stringify({ ...rootProfile,
                settings: { ...rootProfile.settings, movement_speed: 3 } }));
            throw new Error("private-concurrent-edit");
        }
        const active = JSON.parse(await readFile(preview ? readOption("--candidate") : profilePath, "utf8"));
        const speed = active.settings.movement_speed;
        return {
            result: {
                ticks: 60, movement_speed: speed, build_id: "stable-build", engine_build_id: engineHash,
                api_sha256: apiHash, api: { sha256: apiHash, private: "private-api-field", functions: fault === "api" ? [] : [{
                    provider: "maha.world", name: "move", parameters: "entity: Entity, dx: number, dy: number, dz: number",
                    returns: "()", status: "implemented", private: "private-function-field",
                }] },
                run_log: "sample-log", state: {
                    tick: 60, project_revision: revision, entities: [{ id: cube, position: [0, speed - 0.75, 0] }],
                },
            },
            project_revision: revision,
        };
    };
    let providerCalls = 0;
    const propose: NonNullable<Parameters<typeof requestChange>[2]> = async ({ context, taskId }) => {
        ++providerCalls;
        assert.equal(taskId, hash(requestId));
        assert.deepEqual(context, {
            preset, modules: rootProfile.modules, movement_speed: 1, ticks: 60,
            setting: { path: "/settings/movement_speed", minimum: 0.01, maximum: 32 },
            api: { sha256: apiHash, name: "maha.move",
                parameters: "entity: Entity, dx: number, dy: number, dz: number", returns: "()" },
        });
        const evidence = {
            provider: "codex" as const, auth: "chatgpt" as const, task_id: taskId,
            thread_id: "thread-123", model: "sample-model", usage: { input_tokens: 6, output_tokens: 8 },
            elapsed_ms: 12, attempts: 1, extra: "private-provider-payload",
        };
        if (fault === "unsupported") return { evidence, change: { operation: "reject", multiplier: null } };
        const change = { operation: "multiply_movement_speed" as const, multiplier: 2 };
        return { evidence, change: fault === "proposal" ? { ...change, path: "private-unallowed-path" } : change };
    };
    const options = { cli, project, requestId, prompt: "Double the speed", model: "sample-model", signal: stop.signal };
    return {
        ask: (prompt = options.prompt) => requestChange({ ...options, prompt }, execute, propose),
        originalText, profilePath, project, requests, commands, providerCalls: () => providerCalls,
    };
}

test("applies the one allowed setting, verifies a 60-tick restart and replays success", async t => {
    const fixtureData = await fixture(t);
    const result = await fixtureData.ask();
    assert.equal(result.status, "succeeded");
    assert.equal(result.revision, 1);
    assert.deepEqual(result.diff, { "/settings/movement_speed": { before: 1, after: 2 } });
    assert.deepEqual(result.after, {
        position: [0, 1.25, 0], revision: 1, build_id: "stable-build", engine_build_id: engineHash,
        api_sha256: apiHash, ticks: 60, run_log: "sample-log",
    });
    assert.deepEqual(result.provider, {
        provider: "codex", auth: "chatgpt", task_id: hash(requestId), thread_id: "thread-123", model: "sample-model",
        usage: { input_tokens: 6, output_tokens: 8 }, attempts: 1, elapsed_ms: 12,
    });
    assert.deepEqual(JSON.parse(await readFile(fixtureData.profilePath, "utf8")), {
        ...rootProfile, settings: { ...rootProfile.settings, movement_speed: 2 },
    });
    assert.deepEqual(await fixtureData.ask(), result);
    assert.equal((await fixtureData.ask("another prompt")).code, "E_REQUEST_REUSED");
    assert.equal(fixtureData.providerCalls(), 1);
    assert.deepEqual(fixtureData.requests, ["maha-ask:" + hash(requestId)]);
    const journal = await readFile(String(result.journal), "utf8");
    assert.doesNotMatch(journal, /private-|Double the speed/);
});

for (const [fault, code] of [
    ["profile", "E_UNSUPPORTED"], ["api", "E_PERMISSION"], ["unsupported", "E_UNSUPPORTED"],
    ["proposal", "E_PROTOCOL"], ["plan", "E_PERMISSION"], ["candidate", "E_AGENT"],
] as const) {
    test(`does not commit when the ${fault} fails validation`, async t => {
        const fixtureData = await fixture(t, fault);
        const result = await fixtureData.ask();
        assert.equal(result.status, "failed");
        assert.equal(result.code, code);
        assert.deepEqual(fixtureData.requests, []);
        assert.equal(await readFile(fixtureData.profilePath, "utf8"), fixtureData.originalText);
        assert.equal(fixtureData.providerCalls(), fault === "profile" || fault === "api" ? 0 : 1);
        if (fault === "profile") assert.deepEqual(fixtureData.commands, ["project"]);
        if (fault === "candidate") {
            assert.deepEqual(result.diff, { "/settings/movement_speed": { before: 1, after: 2 } });
            assert.equal((result.recovery as { status: string }).status, "unchanged");
        }
        assert.doesNotMatch(JSON.stringify(result), /private-|Double the speed/);
    });
}

for (const fault of ["restart", "cancel", "lost-ack", "rollback-lost-ack"] as const) {
    test(`recovers the committed setting and verifies the old Player after ${fault}`, async t => {
        const fixtureData = await fixture(t, fault);
        const result = await fixtureData.ask();
        assert.equal(result.status, "failed");
        assert.equal(result.code, fault === "cancel" ? "E_CANCELLED" : "E_AGENT");
        assert.deepEqual(result.recovery, {
            status: "restored", position: [0, 0.25, 0], revision: 2, build_id: "stable-build", engine_build_id: engineHash,
            api_sha256: apiHash, ticks: 60, run_log: "sample-log",
        });
        assert.deepEqual(JSON.parse(await readFile(fixtureData.profilePath, "utf8")), rootProfile);
        assert.deepEqual(fixtureData.requests, ["maha-ask:" + hash(requestId), "maha-ask-rollback:" + hash(requestId)]);
        assert.doesNotMatch(JSON.stringify(result), /private-/);
    });
}

test("does not overwrite an intervening user edit", async t => {
    const fixtureData = await fixture(t, "edit");
    const result = await fixtureData.ask();
    assert.deepEqual(result.recovery, { status: "needs_attention", applied_revision: 1 });
    assert.deepEqual(fixtureData.requests, ["maha-ask:" + hash(requestId)]);
    assert.equal(JSON.parse(await readFile(fixtureData.profilePath, "utf8")).settings.movement_speed, 3);
});

test("rejects redirected journal storage before resolving or invoking the model", async t => {
    const fixtureData = await fixture(t);
    const metadata = join(fixtureData.project, ".maha");
    const destination = join(fixtureData.project, "alternate-journal");
    await mkdir(metadata);
    await mkdir(destination);
    await symlink(destination, join(metadata, "ask"), process.platform === "win32" ? "junction" : "dir");
    const result = await fixtureData.ask();
    assert.equal(result.code, "E_PERMISSION");
    assert.deepEqual(fixtureData.commands, []);
    assert.equal(fixtureData.providerCalls(), 0);
});

test("observes the cancellation marker before work and while work is running", async t => {
    const fixtureData = await fixture(t);
    const existing = join(fixtureData.project, "existing-cancel");
    await writeFile(existing, "");
    const preflight = new AbortController();
    const stopPreflight = await watchCancellation(existing, preflight);
    t.after(stopPreflight);
    assert.equal(preflight.signal.aborted, true);

    const later = join(fixtureData.project, "later-cancel");
    const running = new AbortController();
    const stopWatching = await watchCancellation(later, running);
    t.after(stopWatching);
    assert.equal(running.signal.aborted, false);
    const observed = new Promise<boolean>(resolve => {
        const timeout = setTimeout(() => resolve(false), 2_000);
        running.signal.addEventListener("abort", () => {
            clearTimeout(timeout);
            resolve(true);
        }, { once: true });
    });
    await writeFile(later, "");
    assert.equal(await observed, true);
});
