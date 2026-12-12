import { createHash, randomUUID } from "node:crypto";
import { readFile, writeFile, mkdir, rename, rm, realpath } from "node:fs/promises";
import { join } from "node:path";
import { spawn } from "node:child_process";
import { parseArgs } from "node:util";
import { proposeChange, ProviderError } from "./provider.ts";

type RecordValue = Record<string, unknown>;
const object = (value: unknown): value is RecordValue => (
    typeof value === "object" && value !== null && !Array.isArray(value)
);
const hash = (text: string) => createHash("sha256").update(text).digest("hex");
const number = (value: unknown): number => {
    if (typeof value !== "number" || !Number.isFinite(value)) throw new Error("Numeric project setting is invalid");
    return value;
};

type Reply = { result: RecordValue; project_revision: number };
type AskOptions = {
    cli: string; project: string; requestId: string; prompt: string;
    apiKey: string | undefined; model: string | undefined; signal: AbortSignal;
};
const cube = "10000000-0000-4000-8000-000000000001";

function position(run: RecordValue) {
    if (!object(run.state) || !Array.isArray(run.state.entities)) throw new Error("Missing active scene");
    const entity = run.state.entities.find((item: unknown) => object(item) && item.id === cube);
    if (!object(entity) || !Array.isArray(entity.position) || entity.position.length !== 3) {
        throw new Error("Missing primitive transform");
    }
    return entity.position.map(number);
}

async function command(cli: string, cwd: string, signal: AbortSignal, args: string[]): Promise<Reply> {
    const env = { ...process.env };
    for (const key of Object.keys(env)) {
        if (["OPENAI_API_KEY", "MAHA_OPENAI_API_KEY"].includes(key.toUpperCase())) delete env[key];
    }
    return new Promise((resolve, reject) => {
        const child = spawn(cli, [...args, "--json"], {
            cwd, env, windowsHide: true, signal, stdio: ["ignore", "pipe", "ignore"],
        });
        let stdout = "";
        child.stdout.setEncoding("utf8");
        child.stdout.on("data", (chunk: string) => {
            stdout += chunk;
            if (stdout.length > 4 * 1024 * 1024) child.kill();
        });
        child.once("error", () => reject(new Error("Engine CLI execution failed or was cancelled")));
        child.once("close", (code) => {
            try {
                const value: unknown = JSON.parse(stdout);
                if (code !== 0 || !object(value) || value.status !== "succeeded" || !object(value.result)) {
                    const diagnostic = object(value) && Array.isArray(value.diagnostics) && object(value.diagnostics[0])
                        ? value.diagnostics[0].code : "E_COMMAND";
                    throw new Error("Engine CLI rejected " + args.slice(0, 2).join(" ") + " (" + diagnostic + ")");
                }
                resolve({ result: value.result, project_revision: number(value.project_revision) });
            } catch (error) {
                reject(error);
            }
        });
    });
}

async function atomicRecord(file: string, record: unknown) {
    const staged = file + "." + randomUUID();
    try {
        await writeFile(staged, JSON.stringify(record, null, 2) + "\n", { flag: "wx", mode: 0o600 });
        await rename(staged, file);
    } finally {
        await rm(staged, { force: true }).catch(() => {});
    }
}

function samePosition(expected: number[], actual: number[]) {
    return expected.every((value, axis) => Math.abs(value - actual[axis]) < 1e-6);
}

function playerEvidence(reply: Reply) {
    const { build_id, api_sha256, ticks, run_log } = reply.result;
    if (typeof build_id !== "string" || !build_id || typeof api_sha256 !== "string" || !api_sha256 || ticks !== 60) {
        throw new Error("Player did not identify the build, API surface and 60-tick run");
    }
    return { build_id, api_sha256, ticks, run_log, position: position(reply.result), revision: reply.project_revision };
}

function samePlayer(expected: ReturnType<typeof playerEvidence>, actual: ReturnType<typeof playerEvidence>) {
    return expected.build_id === actual.build_id && expected.api_sha256 === actual.api_sha256;
}

export async function requestChange(options: AskOptions, execute = command, propose = proposeChange): Promise<RecordValue> {
    const { requestId: id, prompt, apiKey, model, signal } = options;
    if (!/^[A-Za-z0-9_.-]{1,100}$/.test(id) || !prompt.trim() || prompt.length > 4096) {
        throw new Error("Expected a request ID and a short movement request");
    }
    const cli = await realpath(options.cli);
    const root = await realpath(options.project);
    const projectFile = join(root, "project.maha.json");
    const work = join(root, ".maha", "ask", hash(id));
    const recordFile = join(work, "journal.json");
    const originalFile = join(work, "original.json");
    const promptDigest = hash(prompt);
    const engine = (...args: string[]) => execute(cli, root, signal, args);
    const run = (extra: string[] = [], runSignal = signal) => execute(cli, root, runSignal,
        ["run", "--project", root, "--headless", "--ticks", "60", "--reuse-native", ...extra]);

    let record: RecordValue = { request_id: id, prompt_sha256: promptDigest, status: "started" };
    let ownsRecord = false;
    let originalPlayer: ReturnType<typeof playerEvidence> | undefined;
    let applied: Reply | undefined;
    try {
        await mkdir(join(root, ".maha", "ask"), { recursive: true });
        let created = true;
        try {
            await mkdir(work);
        } catch (error) {
            if (!object(error) || error.code !== "EEXIST") throw error;
            created = false;
        }

        if (!created) {
            const previous: unknown = JSON.parse(await readFile(recordFile, "utf8"));
            if (!object(previous) || previous.prompt_sha256 !== promptDigest) {
                throw new Error("Request ID already belongs to a different prompt");
            }
            if (previous.status === "succeeded") return previous;
            throw new Error("This request already has a journal; inspect its recorded state before issuing a new request");
        }
        await atomicRecord(recordFile, record);
        ownsRecord = true;

        if (!apiKey || !model) {
            throw new ProviderError("E_AUTH", "Set OPENAI_API_KEY and MAHA_OPENAI_MODEL");
        }
        const base = await engine("project", "validate", "--project", root);
        const originalBytes = await readFile(projectFile);
        const authored: unknown = JSON.parse(originalBytes.toString("utf8").replace(/^\uFEFF/, ""));
        if (!object(authored) || !object(authored.preset) || authored.preset.id !== "foundation.primitive"
            || !object(authored.settings)) {
            throw new Error("AgentHost currently changes the foundation.primitive movement setting");
        }
        const oldSpeed = number(authored.settings.movement_speed ?? 1);
        const before = await run();
        if (before.project_revision !== base.project_revision) throw new Error("Project changed during inspection");
        originalPlayer = playerEvidence(before);
        const proposed = await propose({
            apiKey, model, taskId: hash(id).slice(0, 32), prompt, signal,
            context: { preset: "foundation.primitive", movement_speed: oldSpeed, api: before.result.api },
        });
        record = { ...record, status: "proposed", provider: proposed.evidence, before: originalPlayer };
        if (proposed.change.operation === "reject") {
            throw new ProviderError("E_UNSUPPORTED", "Only the foundation.primitive movement speed can be changed");
        }
        const speed = number(oldSpeed * proposed.change.multiplier);
        record.diff = { "/settings/movement_speed": { before: oldSpeed, after: speed } };
        await atomicRecord(recordFile, record);
        if (speed < 0.01 || speed > 32) throw new Error("Proposed speed is outside the validated range");

        const candidateFile = join(work, "candidate.json");
        const planFile = join(work, "change.plan.json");
        await writeFile(originalFile, originalBytes, { flag: "wx", mode: 0o600 });
        await atomicRecord(candidateFile, { ...authored, settings: { ...authored.settings, movement_speed: speed } });
        const plan = await engine("profile", "plan", "--project", root, "--candidate", candidateFile);
        const digest = createHash("sha256").update(originalBytes).digest("hex");
        if (plan.project_revision !== base.project_revision || plan.result.base_profile_sha256 !== digest) {
            throw new Error("Project changed since the proposal was prepared");
        }
        await atomicRecord(planFile, plan.result);
        const preview = playerEvidence(await run(["--candidate", candidateFile]));
        const [x, y, z] = originalPlayer.position;
        if (preview.revision !== base.project_revision || !samePlayer(originalPlayer, preview) ||
            !samePosition([x, y + speed - oldSpeed, z], preview.position)) {
            throw new Error("Verified candidate did not move as requested");
        }

        record = { ...record, status: "ready", plan_sha256: plan.result.plan_sha256, candidate: preview };
        await atomicRecord(recordFile, record);
        signal.throwIfAborted();
        // Let the native transaction report its revision before handling cancellation.
        applied = await execute(cli, root, new AbortController().signal,
            ["change", "apply", "--project", root, "--plan", planFile, "--request-id", id]);
        signal.throwIfAborted();
        const after = playerEvidence(await run());
        if (after.revision !== applied.project_revision || !samePlayer(preview, after) ||
            !samePosition(preview.position, after.position)) {
            throw new Error("Restarted Player differs from the validated candidate");
        }
        record = { ...record, status: "succeeded", revision: applied.project_revision, after, journal: recordFile };
        await atomicRecord(recordFile, record);
        return record;
    } catch (error) {
        let recovery: unknown = { status: "unapplied" };
        if (ownsRecord && originalPlayer) {
            try {
                const recoverySignal = AbortSignal.timeout(30_000);
                const recoveryCommand = (...args: string[]) =>
                    execute(cli, root, recoverySignal, args);
                let expectedRevision = originalPlayer.revision;
                if (applied) {
                    const rollback = await recoveryCommand("profile", "plan", "--project", root,
                        "--candidate", originalFile);
                    if (rollback.project_revision !== applied.project_revision ||
                        rollback.result.base_profile_sha256 !== applied.result.project_sha256) {
                        throw new Error("Project changed during recovery");
                    }
                    const rollbackFile = join(work, "rollback.plan.json");
                    await atomicRecord(rollbackFile, rollback.result);
                    const restored = await recoveryCommand("change", "apply", "--project", root, "--plan", rollbackFile,
                        "--request-id", "maha-ask-rollback:" + hash(id));
                    expectedRevision = restored.project_revision;
                }
                const verified = playerEvidence(await run([], recoverySignal));
                if (verified.revision !== expectedRevision || !samePlayer(originalPlayer, verified) ||
                    !samePosition(originalPlayer.position, verified.position)) {
                    throw new Error("The last known Player state could not be confirmed");
                }
                recovery = { status: applied ? "restored" : "unchanged", ...verified };
            } catch {
                recovery = { status: "needs_attention", applied_revision: applied?.project_revision };
            }
        }
        if (error instanceof ProviderError && error.attempt) record.provider = error.attempt;
        const safe = { ...record, status: "failed", recovery, journal: recordFile,
            code: signal.aborted ? "E_CANCELLED" : error instanceof ProviderError ? error.code : "E_AGENT",
            message: error instanceof Error ? error.message : "AgentHost failed" };
        if (ownsRecord) await atomicRecord(recordFile, safe);
        return safe;
    }
}

async function main() {
    const stop = new AbortController();
    const cancel = () => stop.abort();
    process.once("SIGINT", cancel);
    process.once("SIGTERM", cancel);
    try {
        const { values } = parseArgs({ options: {
            cli: { type: "string" }, project: { type: "string" },
            "request-id": { type: "string" }, prompt: { type: "string" },
        }, strict: true });
        const result = await requestChange({
            cli: values.cli ?? "", project: values.project ?? "", requestId: values["request-id"] ?? "",
            prompt: values.prompt ?? "", apiKey: process.env.MAHA_OPENAI_API_KEY || process.env.OPENAI_API_KEY,
            model: process.env.MAHA_OPENAI_MODEL, signal: stop.signal,
        });
        console.log(JSON.stringify(result));
        if (result.status !== "succeeded") process.exitCode = 1;
    } catch {
        console.log(JSON.stringify({ status: "failed", code: "E_AGENT", message: "AgentHost could not read its command or project" }));
        process.exitCode = 1;
    } finally {
        process.off("SIGINT", cancel);
        process.off("SIGTERM", cancel);
    }
}

if (process.argv[1] && import.meta.filename === await realpath(process.argv[1])) await main();
