import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import type { TestContext } from "node:test";
import { requestChange } from "./index.ts";
import type { ProviderEvidence } from "./provider.ts";

const apiKey = "workflow-test-key";
const cube = "10000000-0000-4000-8000-000000000001";
const originalProfile = {
    preset: { id: "foundation.primitive" },
    settings: { movement_speed: 1, other: "preserved" },
    modules: [{ id: "maha.world" }],
};
const providerEvidence: ProviderEvidence = {
    provider: "openai", client_request_id: "client-request", request_id: "provider-request",
    response_id: "sample-response", model: "sample-model", usage: { input_tokens: 6, output_tokens: 8 },
    elapsed_ms: 12, attempts: 1,
};

async function fixture(t: TestContext, fault?: "unsupported" | "candidate" | "restart" | "cancel" | "edit") {
    const project = await mkdtemp(join(tmpdir(), "maha-workflow-"));
    t.after(() => rm(project, { force: true, recursive: true }));
    const profilePath = join(project, "project.maha.json");
    const cli = process.execPath;
    const stop = new AbortController();
    const originalText = JSON.stringify(originalProfile, null, 2) + "\n";
    await writeFile(profilePath, originalText);
    let revision = 0;
    const requests: string[] = [];

    const execute: NonNullable<Parameters<typeof requestChange>[1]> = async (_, __, signal, args) => {
        signal.throwIfAborted();
        assert.equal(args.includes(apiKey), false);
        const cmd = args[0];
        const readOption = (flag: string) => args[args.indexOf(flag) + 1];
        if (cmd === "project") return { result: {}, project_revision: revision };
        if (cmd === "profile") {
            const base = await readFile(profilePath);
            const candidate = JSON.parse(await readFile(readOption("--candidate"), "utf8"));
            return { result: { candidate, plan_sha256: "plan-hash",
                base_profile_sha256: createHash("sha256").update(base).digest("hex") }, project_revision: revision };
        }
        if (cmd === "change") {
            const plan = JSON.parse(await readFile(readOption("--plan"), "utf8"));
            const id = readOption("--request-id");
            requests.push(id);
            const applied = JSON.stringify(plan.candidate);
            await writeFile(profilePath, applied);
            ++revision;
            if (fault === "cancel" && revision === 1) stop.abort();
            return { result: { project_sha256: createHash("sha256").update(applied).digest("hex") },
                project_revision: revision };
        }
        assert.equal(cmd, "run");
        const preview = args.includes("--candidate");
        if (preview && fault === "candidate") throw new Error("Candidate rejected by Player");
        if (revision === 1 && fault === "restart") throw new Error("Restart failed");
        if (revision === 1 && fault === "edit") {
            await writeFile(profilePath, JSON.stringify({ ...originalProfile,
                settings: { ...originalProfile.settings, movement_speed: 3 } }));
            throw new Error("Restart failed after an intervening user edit");
        }
        const source = preview ? readOption("--candidate") : profilePath;
        const profile = JSON.parse(await readFile(source, "utf8"));
        const result = {
            ticks: 60, build_id: "stable-build", api_sha256: "stable-api", api: { functions: ["move"] },
            run_log: "sample-log", state: { entities: [{ id: cube, position: [0, profile.settings.movement_speed - 0.75, 0] }] },
        };
        return { result, project_revision: revision };
    };
    let providerCalls = 0;
    const propose: NonNullable<Parameters<typeof requestChange>[2]> = async ({ context }) => {
        ++providerCalls;
        assert.deepEqual(context, { preset: "foundation.primitive", movement_speed: 1, api: { functions: ["move"] } });
        return { evidence: providerEvidence, change: fault === "unsupported"
            ? { operation: "reject", multiplier: null }
            : { operation: "multiply_movement_speed", multiplier: 2 } };
    };
    const options = { cli, project, requestId: "workflow-1", prompt: "double speed",
        apiKey, model: "sample-model", signal: stop.signal };
    const ask = () => requestChange(options, execute, propose);
    const readProfile = async () => JSON.parse(await readFile(profilePath, "utf8"));
    return { ask, originalText, profilePath, readProfile, requests, providerCalls: () => providerCalls };
}

test("the rollback does not overwrite an intervening profile edit", async t => {
    const test = await fixture(t, "edit");
    const result = await test.ask();
    assert.deepEqual(result.recovery, { status: "needs_attention", applied_revision: 1 });
    assert.deepEqual(test.requests, ["workflow-1"]);
    assert.equal((await test.readProfile()).settings.movement_speed, 3);
});

test("records the verified movement change and reuses a completed request", async t => {
    const test = await fixture(t);
    const result = await test.ask();
    assert.equal(result.status, "succeeded");
    assert.equal(result.revision, 1);
    assert.deepEqual(result.provider, providerEvidence);
    assert.deepEqual(result.diff, { "/settings/movement_speed": { before: 1, after: 2 } });
    assert.deepEqual(result.after, {
        position: [0, 1.25, 0], revision: 1, build_id: "stable-build", api_sha256: "stable-api",
        ticks: 60, run_log: "sample-log",
    });
    assert.deepEqual(await test.readProfile(), {
        ...originalProfile, settings: { ...originalProfile.settings, movement_speed: 2 },
    });
    assert.deepEqual(await test.ask(), result);
    assert.deepEqual(test.requests, ["workflow-1"]);
    assert.equal(test.providerCalls(), 1);
    const journal = await readFile(String(result.journal), "utf8");
    assert.equal(journal.includes(apiKey), false);
    assert.equal(journal.includes("double speed"), false);
});

test("a rejected candidate keeps its diff and verifies the previous Player", async t => {
    const test = await fixture(t, "candidate");
    const result = await test.ask();
    assert.equal(result.status, "failed");
    assert.deepEqual(result.provider, providerEvidence);
    assert.deepEqual(result.diff, { "/settings/movement_speed": { before: 1, after: 2 } });
    assert.deepEqual(result.recovery, {
        status: "unchanged", position: [0, 0.25, 0], revision: 0, build_id: "stable-build", api_sha256: "stable-api",
        ticks: 60, run_log: "sample-log",
    });
    assert.deepEqual(test.requests, []);
    assert.equal(await readFile(test.profilePath, "utf8"), test.originalText);
});

test("an unsupported provider choice is recorded without writing the project", async t => {
    const test = await fixture(t, "unsupported");
    const result = await test.ask();
    assert.equal(result.code, "E_UNSUPPORTED");
    assert.deepEqual(result.provider, providerEvidence);
    assert.deepEqual(test.requests, []);
    assert.equal(await readFile(test.profilePath, "utf8"), test.originalText);
});

for (const fault of ["restart", "cancel"] as const) {
    test(`rolls back and verifies the previous Player after ${fault}`, async t => {
        const test = await fixture(t, fault);
        const result = await test.ask();
        assert.equal(result.code, fault === "cancel" ? "E_CANCELLED" : "E_AGENT");
        assert.deepEqual(result.recovery, {
            status: "restored", position: [0, 0.25, 0], revision: 2, build_id: "stable-build", api_sha256: "stable-api",
            ticks: 60, run_log: "sample-log",
        });
        assert.deepEqual(await test.readProfile(), originalProfile);
        assert.equal(test.requests[0], "workflow-1");
        assert.match(test.requests[1], /^maha-ask-rollback:[0-9a-f]{64}$/);
    });
}
