import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, readFile, realpath, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test, type TestContext } from "node:test";
import { requestChange } from "./index.ts";
import { AgentError } from "./protocol.ts";

const preset = "action.third_person.pbr";
const next = "action.top_down.toon";
const presets = await Promise.all([preset, next].map(async id =>
    JSON.parse(await readFile(join(import.meta.dirname, "../../presets", id + ".preset.json"), "utf8"))));
const hash = (text: string) => createHash("sha256").update(text).digest("hex");
const damage = { min: 1, max: 10000, default: 10, value: 10 };
const secret = "private-project-value";
const prompt = "탑다운 툰에 공격력 두 배";
type Fault = "proposal" | "plan" | "root" | "stale" | "scene" | "build" | "restart" | "edit" | "lock"
    | "lost-ack" | "cancel" | "capture";

async function fixture(t: TestContext, fault?: Fault, softwareDx12 = false) {
    const root = await realpath(tmpdir());
    const project = await mkdtemp(join(root, "maha-arena-ask-"));
    t.after(async () => {
        const resolved = await realpath(project);
        if (resolved === project && dirname(resolved) === root) await rm(project, { recursive: true, force: true });
    });
    const file = join(project, "project.maha.json");
    const original = { name: secret, preset: { id: preset }, bindings: presets[0].bindings, modules: presets[0].modules,
        settings: { ...presets[0].settings, private: secret } };
    await writeFile(file, JSON.stringify(original));
    const stop = new AbortController();
    const requests: Record<string, unknown> = {};
    let revision = 0;
    let calls = 0;
    const commands: string[] = [];
    const captures = new Set<string>();
    function build() {
        return { revision, build_id: "native-" + revision, engine_build_id: hash("player"),
            built_lock_sha256: hash("built-lock"), lock_sha256: hash("selection") };
    }
    function player(wrong = false) {
        const { bindings } = presets[revision === 1 ? 1 : 0];
        return {
            ...build(), ticks: 2, capture_tick: 2, render_snapshot: { tick: 2, project_revision: revision },
            run_log: "player.log", camera: { provider: bindings["camera.primary"] },
            render_style: { provider: bindings["render.style"] },
            arena: { current: { combat: { damage: wrong ? 999 : revision === 1 ? 20 : 10 } } },
            gpu: { errors: 0, software_adapter: softwareDx12, submitted_frames: 2, shared_scene: { frames: 2 } },
        };
    }
    const execute: NonNullable<Parameters<typeof requestChange>[1]> = async (_, __, signal, args) => {
        signal.throwIfAborted();
        commands.push(args[0]);
        const option = (name: string) => args[args.indexOf(name) + 1];
        const bytes = await readFile(file, "utf8");
        const active = JSON.parse(bytes);
        const lock = { project_profile: active.preset.id, input_sha256: hash(bytes) };
        if (args[0] === "project") {
            const result = args[1] === "validate" ? lock : { ...active, revision, preset: active.preset.id,
                parameters: { damage: { ...damage, private: secret } }, lock,
                presets: [...presets, { id: "untrusted.preset" }] };
            return { result, project_revision: revision };
        }
        if (args[0] === "profile") {
            if (!revision) {
                assert.equal(option("--preset"), next);
                assert.equal(option("--set"), "combat.rules.damage=20");
                assert.ok(!args.includes("--candidate"));
            }
            const candidate = revision ? JSON.parse(await readFile(option("--candidate"), "utf8"))
                : { ...active, preset: { id: next }, bindings: presets[1].bindings, modules: presets[1].modules, settings: { ...active.settings,
                    combat: { ...active.settings.combat, rules: { damage: 20 } } } };
            if (fault === "plan") candidate.settings.movement_speed = 200;
            if (fault === "root") candidate.modules = [...candidate.modules, { id: "unknown", version: "1.0.0" }];
            const bindings = Object.keys(active.bindings).sort().filter(slot => active.bindings[slot] !== candidate.bindings[slot])
                .map(slot => ({ slot, from: active.bindings[slot], to: candidate.bindings[slot] }));
            const result = {
                status: "ready", candidate, base_profile: active.preset.id, target_profile: candidate.preset.id,
                base_revision: revision, base_profile_sha256: hash(bytes), plan_sha256: hash("plan" + revision),
                base_lock_sha256: revision ? hash("lock" + revision) : null,
                base_scene_sha256: fault === "scene" ? hash("intervening scene") : null,
                candidate_profile_sha256: hash(JSON.stringify(candidate)), candidate_lock_sha256: hash("lock" + (revision + 1)),
                added_modules: bindings.map(item => item.to), removed_modules: bindings.map(item => item.from),
                binding_changes: bindings,
            };
            await writeFile(option("--output-plan"), JSON.stringify(result));
            return { result, project_revision: fault === "stale" ? revision + 1 : revision };
        }
        assert.equal(args.includes("--software-dx12"), softwareDx12);
        if (args[0] === "change") {
            const plan = JSON.parse(await readFile(option("--plan"), "utf8"));
            assert.equal(Number(option("--expected-revision")), revision);
            assert.equal(plan.base_revision, revision);
            if (fault === "build") throw new AgentError("E_BUILD_STALE", "Build failed");
            await writeFile(file, JSON.stringify(plan.candidate));
            ++revision;
            await writeFile(join(project, "modules.lock.json"), "lock" + revision);
            const id = option("--request-id");
            const result = { request_id: id, revision, status: "committed", plan_sha256: plan.plan_sha256,
                project_sha256: plan.candidate_profile_sha256, lock_sha256: plan.candidate_lock_sha256,
                build: build(), player: player() };
            requests[id] = { payload_sha256: plan.plan_sha256, reply: result };
            await writeFile(join(project, ".maha", "revision.json"), JSON.stringify({ revision, requests }));
            if (fault === "lost-ack" && revision === 1) throw new Error(secret);
            if (fault === "cancel" && revision === 1) stop.abort();
            return { result, project_revision: revision };
        }
        assert.equal(args[0], "run");
        assert.equal(option("--ticks"), "2");
        assert.ok(args.includes("--capture"));
        const capture = option("--capture");
        assert.ok(!captures.has(capture));
        captures.add(capture);
        if (!(fault === "capture" && revision === 1)) await writeFile(capture, "BM" + "0".repeat(54), { flag: "wx" });
        if (fault === "edit") await writeFile(file, JSON.stringify({ ...active, name: "intervening edit" }));
        if (fault === "lock") await writeFile(join(project, "modules.lock.json"), "intervening edit");
        return { result: player(revision === 1 && fault === "restart"), project_revision: revision };
    };
    const configure: NonNullable<Parameters<typeof requestChange>[3]> = async ({ taskId, context }) => {
        ++calls;
        assert.deepEqual(context, { preset, presets: [preset, next], damage });
        return {
            change: { operation: "configure_action", preset: next, damage: fault === "proposal" ? 0 : 20 },
            evidence: { provider: "codex", auth: "chatgpt", model: "fixture", task_id: taskId, thread_id: "thread",
                attempts: 1, elapsed_ms: 10, usage: { input_tokens: 3, output_tokens: 5 } },
        };
    };
    const options = { cli: process.execPath, project, prompt, requestId: "arena-1", softwareDx12,
        expectedRevision: 0, signal: stop.signal };
    return {
        ask: (expectedRevision = 0) => requestChange({ ...options, expectedRevision }, execute, undefined, configure),
        read: async () => JSON.parse(await readFile(file, "utf8")),
        original, commands, calls: () => calls, revision: () => revision,
    };
}

test("inspects, plans and applies a preset and damage together, checks the restarted Player and replays the result", async t => {
    const flow = await fixture(t);
    const result = await flow.ask();
    assert.equal(result.status, "succeeded");
    assert.equal(result.revision, 1);
    assert.deepEqual(result.candidate, result.after);
    assert.deepEqual(await flow.ask(), result);
    assert.equal((await flow.ask(1)).code, "E_REQUEST_REUSED");
    assert.deepEqual(flow.commands, ["project", "project", "profile", "change", "run"]);
    assert.equal(flow.calls(), 1);
    assert.equal((await flow.read()).settings.combat.rules.damage, 20);
    assert.equal((await flow.read()).preset.id, next);
    assert.doesNotMatch(await readFile(String(result.journal), "utf8"), /private-|탑다운/);
});

test("rejects a stale editor request before requesting a proposal", async t => {
    const flow = await fixture(t);
    assert.equal((await flow.ask(1)).code, "E_STALE_REVISION");
    assert.equal(flow.calls(), 0);
    assert.equal(flow.revision(), 0);
});

test("captures the restarted frame with the requested software adapter", async t => {
    const flow = await fixture(t, undefined, true);
    const result = await flow.ask();
    assert.equal(result.status, "succeeded");
});

for (const [fault, code, recovery] of [
    ["proposal", "E_PROTOCOL", "unapplied"], ["plan", "E_PERMISSION", "unapplied"], ["root", "E_PERMISSION", "unapplied"],
    ["stale", "E_STALE_REVISION", "unapplied"], ["scene", "E_STALE_REVISION", "unapplied"],
    ["build", "E_BUILD_STALE", "unchanged"],
    ["restart", "E_CANDIDATE", "restored"], ["cancel", "E_CANCELLED", "restored"],
    ["capture", "E_CANDIDATE", "restored"],
    ["lost-ack", "E_AGENT", "restored"], ["edit", "E_STALE_REVISION", "needs_attention"],
    ["lock", "E_STALE_REVISION", "needs_attention"],
] as const) {
    test(`protects the active arena on ${fault}`, async t => {
        const flow = await fixture(t, fault);
        const result = await flow.ask();
        assert.equal(result.status, "failed");
        assert.equal(result.code, code);
        assert.equal((result.recovery as { status: string }).status, recovery);
        if (fault === "edit" || fault === "lock") {
            if (fault === "edit") assert.equal((await flow.read()).name, "intervening edit");
            assert.equal(flow.revision(), 1);
        } else {
            assert.deepEqual(await flow.read(), flow.original);
            assert.equal(flow.revision(), recovery === "restored" ? 2 : 0);
        }
        assert.doesNotMatch(JSON.stringify(result), /private-|탑다운/);
    });
}
