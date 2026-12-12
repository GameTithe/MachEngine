import { spawn } from "node:child_process";
import { createHash, randomUUID } from "node:crypto";
import { lstat, mkdir, mkdtemp, readFile, realpath, rename, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, isAbsolute, join, relative } from "node:path";
import { isDeepStrictEqual, parseArgs } from "node:util";
import { parseChange, proposeChange, ProviderError } from "./provider.ts";

type RecordValue = Record<string, unknown>;
type Reply = { result: RecordValue; project_revision: number };
type AskOptions = {
    cli: string; project: string; requestId: string; prompt: string;
    model?: string; signal: AbortSignal;
};
type Profile = RecordValue & { settings: RecordValue };
type Snapshot = { revision: number; sha256: string };
type PlannedChange = { file: string; sha256: string; candidateSha256: string; base: Snapshot };
type Position = [number, number, number];
type PlayerEvidence = {
    build_id: string; engine_build_id: string; api_sha256: string; ticks: number;
    run_log: string; position: Position; revision: number;
};

const preset = "foundation.primitive";
const cube = "10000000-0000-4000-8000-000000000001";
const ticks = 60;
const minSpeed = 0.01;
const maxSpeed = 32;
const maxPromptLength = 4096;
const commandTimeoutMs = 30_000;
const sha256Pattern = /^[a-f0-9]{64}$/;
const secretEnvironment = /^(?:(?:MAHA|AZURE)_)*(?:OPENAI|CODEX|CHATGPT)_(?:[A-Z\d]+_)*(?:API_KEY(?:_FILE)?|TOKEN(?:_FILE)?)$/i;

class AgentError extends Error {
    readonly code: string;
    constructor(code: string, message: string) {
        super(message);
        this.code = code;
    }
}

function object(value: unknown): value is RecordValue {
    return typeof value === "object" && value !== null && !Array.isArray(value);
}

function digest(bytes: string | Buffer): string {
    return createHash("sha256").update(bytes).digest("hex");
}

function revision(value: unknown): value is number {
    return typeof value === "number" && Number.isSafeInteger(value) && value >= 0;
}

function hashString(value: unknown): value is string {
    return typeof value === "string" && sha256Pattern.test(value);
}

function bounded(signal: AbortSignal): AbortSignal {
    return AbortSignal.any([signal, AbortSignal.timeout(commandTimeoutMs)]);
}

async function command(cli: string, cwd: string, signal: AbortSignal, args: string[]): Promise<Reply> {
    signal.throwIfAborted();
    const env = Object.fromEntries(Object.entries(process.env).filter(([name]) => !secretEnvironment.test(name)));
    return new Promise((resolve, reject) => {
        const child = spawn(cli, [...args, "--json"], {
            cwd, env, shell: false, windowsHide: true, signal, stdio: ["ignore", "pipe", "ignore"],
        });
        const output: Buffer[] = [];
        let bytes = 0;
        let oversized = false;
        child.stdout.on("data", (chunk: Buffer) => {
            if (oversized) return;
            bytes += chunk.length;
            if (bytes > 4 * 1024 * 1024) {
                oversized = true;
                output.length = 0;
                child.kill();
            } else {
                output.push(chunk);
            }
        });
        child.once("error", () => reject(new AgentError(
            signal.aborted ? "E_TIMEOUT" : "E_COMMAND", "Engine CLI could not complete the command")));
        child.once("close", (code) => {
            if (oversized) {
                reject(new AgentError("E_PROTOCOL", "Engine CLI response exceeded its byte limit"));
                return;
            }
            let value: unknown;
            try {
                value = JSON.parse(Buffer.concat(output).toString("utf8"));
            } catch {
                reject(new AgentError("E_PROTOCOL", "Engine CLI returned an invalid JSON response"));
                return;
            }
            if (code !== 0 || !object(value) || value.status !== "succeeded" || !object(value.result)
                || !revision(value.project_revision)) {
                const raw = object(value) && Array.isArray(value.diagnostics) && object(value.diagnostics[0])
                    ? value.diagnostics[0].code : undefined;
                const diagnostic = typeof raw === "string" && /^E_[A-Z0-9_]{1,48}$/.test(raw) ? raw : "E_COMMAND";
                reject(new AgentError(diagnostic, "Engine CLI rejected the command"));
                return;
            }
            resolve({ result: value.result, project_revision: value.project_revision });
        });
    });
}

async function atomicRecord(file: string, record: unknown): Promise<void> {
    const staged = file + "." + randomUUID();
    try {
        await writeFile(staged, JSON.stringify(record, null, 2) + "\n", { flag: "wx", mode: 0o600 });
        await rename(staged, file);
    } finally {
        await rm(staged, { force: true }).catch(() => {});
    }
}

async function localDirectory(path: string): Promise<boolean> {
    let created = true;
    try {
        await mkdir(path);
    } catch (error) {
        if (!object(error) || error.code !== "EEXIST") throw error;
        created = false;
    }
    const stat = await lstat(path);
    if (!stat.isDirectory() || stat.isSymbolicLink() || relative(path, await realpath(path))) {
        throw new AgentError("E_PERMISSION", "AgentHost requires a local journal directory");
    }
    return created;
}

function profileFrom(bytes: Buffer): Profile {
    let value: unknown;
    try {
        value = JSON.parse(bytes.toString("utf8").replace(/^\uFEFF/, ""));
    } catch {
        throw new AgentError("E_PROTOCOL", "Project profile is invalid JSON");
    }
    if (!object(value) || !object(value.preset) || value.preset.id !== preset || !object(value.settings)) {
        throw new AgentError("E_UNSUPPORTED", "AgentHost changes only the foundation.primitive movement setting");
    }
    return { ...value, settings: value.settings };
}

function speedOf(value: unknown): number {
    if (typeof value !== "number" || !Number.isFinite(value) || value < minSpeed || value > maxSpeed) {
        throw new AgentError("E_CANDIDATE", "Movement speed is outside the supported setting range");
    }
    return value;
}

function playerEvidence(reply: Reply): PlayerEvidence {
    const { build_id, engine_build_id, api_sha256, ticks: actualTicks, run_log, state } = reply.result;
    if (typeof build_id !== "string" || !build_id || !hashString(engine_build_id) || !hashString(api_sha256)
        || actualTicks !== ticks || typeof run_log !== "string" || !run_log || !object(state)
        || state.tick !== ticks || state.project_revision !== reply.project_revision || !Array.isArray(state.entities)) {
        throw new AgentError("E_PROTOCOL", "Player did not return comparable 60-tick evidence");
    }
    const entity = state.entities.find((item: unknown) => object(item) && item.id === cube);
    const position = object(entity) ? entity.position : undefined;
    if (!Array.isArray(position) || position.length !== 3
        || !position.every(value => typeof value === "number" && Number.isFinite(value))) {
        throw new AgentError("E_PROTOCOL", "Player did not report the primitive transform");
    }
    return { build_id, engine_build_id, api_sha256, ticks, run_log,
        position: [position[0], position[1], position[2]], revision: reply.project_revision };
}

function sameRun(reference: PlayerEvidence, actual: PlayerEvidence, expectedRevision: number,
    expectedPosition: Position = reference.position): boolean {
    return actual.revision === expectedRevision && actual.build_id === reference.build_id
        && actual.engine_build_id === reference.engine_build_id && actual.api_sha256 === reference.api_sha256
        && expectedPosition.every((value, axis) => Math.abs(value - actual.position[axis]) <= 0.0001);
}

function scopedContext(lock: RecordValue, api: unknown, apiHash: string, speed: number) {
    if (lock.project_profile !== preset || !Array.isArray(lock.modules) || !object(api)
        || api.sha256 !== apiHash || !Array.isArray(api.functions)) {
        throw new AgentError("E_PERMISSION", "Player did not identify the selected primitive API");
    }
    const modules = lock.modules.map((item: unknown) => {
        if (!object(item) || typeof item.id !== "string" || !/^[a-z][a-z0-9_.]{1,127}$/.test(item.id)
            || typeof item.version !== "string" || !/^\d+\.\d+\.\d+$/.test(item.version)) {
            throw new AgentError("E_PROTOCOL", "Selected module catalog entry is invalid");
        }
        return { id: item.id, version: item.version };
    });
    const move = api.functions.find((item: unknown) => object(item) && item.name === "move"
        && item.provider === "maha.world" && item.status === "implemented");
    const parameters = "entity: Entity, dx: number, dy: number, dz: number";
    if (!object(move) || move.parameters !== parameters || move.returns !== "()") {
        throw new AgentError("E_PERMISSION", "The selected Player does not expose the required movement API");
    }
    return {
        preset, modules, movement_speed: speed, ticks,
        setting: { path: "/settings/movement_speed", minimum: minSpeed, maximum: maxSpeed },
        api: { sha256: apiHash, name: "maha.move", parameters, returns: "()" },
    };
}

function providerRecord(attempt: NonNullable<ProviderError["attempt"]>) {
    const { provider, auth, task_id, model, attempts, elapsed_ms, thread_id, usage } = attempt;
    return { provider, auth, task_id, model, attempts, elapsed_ms, thread_id,
        usage: usage && { input_tokens: usage.input_tokens, output_tokens: usage.output_tokens } };
}

function failure(error: unknown, signal: AbortSignal) {
    if (signal.aborted) return { code: "E_CANCELLED", message: "AgentHost request was cancelled" };
    if (error instanceof AgentError) return { code: error.code, message: error.message };
    if (error instanceof ProviderError) {
        return { code: error.code, message: error.code === "E_AUTH"
            ? "Sign in to Codex with ChatGPT" : "Codex could not provide an allowed proposal" };
    }
    return { code: "E_AGENT", message: "AgentHost could not complete the request" };
}

export async function requestChange(options: AskOptions, execute = command, propose = proposeChange): Promise<RecordValue> {
    const { requestId: id, prompt, model, signal } = options;
    if (!/^[A-Za-z0-9_.-]{1,100}$/.test(id) || !prompt.trim() || prompt.length > maxPromptLength) {
        return { status: "failed", code: "E_ARGUMENT", message: "Expected a request ID and a short movement request" };
    }
    const cli = await realpath(options.cli);
    const root = await realpath(options.project);
    const projectFile = join(root, "project.maha.json");
    const metadata = join(root, ".maha");
    const requestHash = digest(id);
    const journalRoot = join(metadata, "ask");
    const journal = join(journalRoot, requestHash, "journal.json");
    const nativeId = "maha-ask:" + requestHash;
    const promptHash = digest(prompt);
    const engine = (runSignal: AbortSignal, ...args: string[]) => execute(cli, root, runSignal, args);
    const run = (runSignal: AbortSignal, extra: string[] = []) => engine(runSignal,
        "run", "--project", root, "--headless", "--ticks", String(ticks), "--reuse-native", ...extra);
    const validate = (runSignal: AbortSignal) => engine(runSignal, "project", "validate", "--project", root);
    let record: RecordValue = { request_id: id, prompt_sha256: promptHash, status: "started" };
    let ownsJournal = false;
    let tempRoot: string | undefined;
    let work: string | undefined;
    let before: PlayerEvidence | undefined;
    let originalFile: string | undefined;
    let original: Profile | undefined;
    let baseline: Snapshot | undefined;
    let pending: PlannedChange | undefined;
    let committedRevision: number | undefined;

    async function plan(runSignal: AbortSignal, directory: string, name: string,
        candidate: Profile, candidateFile: string, base: Snapshot): Promise<PlannedChange> {
        const response = await engine(runSignal, "profile", "plan", "--project", root, "--candidate", candidateFile);
        const value = response.result;
        if (response.project_revision !== base.revision || value.base_profile_sha256 !== base.sha256) {
            throw new AgentError("E_STALE_REVISION", "Project changed since the proposal was prepared");
        }
        if (value.status !== "ready" || value.base_revision !== base.revision || value.base_profile !== preset
            || value.target_profile !== preset || !hashString(value.plan_sha256) || !hashString(value.candidate_profile_sha256)
            || !isDeepStrictEqual(value.candidate, candidate) || value.minimum_reload_class_at_phase2 !== "session"
            || ![value.added_modules, value.removed_modules, value.binding_changes]
                .every(entries => Array.isArray(entries) && entries.length === 0)) {
            throw new AgentError("E_PERMISSION", "Engine plan exceeds the movement setting permission");
        }
        const file = join(directory, name + ".plan.json");
        await atomicRecord(file, value);
        return { file, sha256: value.plan_sha256, candidateSha256: value.candidate_profile_sha256, base };
    }

    async function apply(runSignal: AbortSignal, change: PlannedChange, requestId: string): Promise<number> {
        const reply = await engine(runSignal, "change", "apply", "--project", root,
            "--plan", change.file, "--request-id", requestId);
        if (reply.project_revision !== change.base.revision + 1 || reply.result.revision !== reply.project_revision
            || reply.result.status !== "committed" || reply.result.request_id !== requestId
            || reply.result.plan_sha256 !== change.sha256 || reply.result.project_sha256 !== change.candidateSha256) {
            throw new AgentError("E_PROTOCOL", "Engine did not acknowledge the expected transaction");
        }
        return reply.project_revision;
    }

    async function checkReceipt(runSignal: AbortSignal, change: PlannedChange, requestId: string) {
        const validated = await validate(runSignal);
        const current = { revision: validated.project_revision, sha256: digest(await readFile(projectFile)) };
        const journalBytes = await readFile(join(metadata, "revision.json"), "utf8").catch((error: unknown) => {
            if (object(error) && error.code === "ENOENT" && current.revision === 0) return "{}";
            throw error;
        });
        const state: unknown = JSON.parse(journalBytes);
        if (!object(state) || (state.revision !== current.revision && !(current.revision === 0 && state.revision === undefined))) {
            throw new AgentError("E_STALE_REVISION", "Project changed while checking the transaction receipt");
        }
        const entry = object(state.requests) ? state.requests[requestId] : undefined;
        if (entry === undefined && isDeepStrictEqual(current, change.base)) return undefined;
        if (!object(entry) || !object(entry.reply) || entry.payload_sha256 !== change.sha256
            || entry.reply.request_id !== requestId || entry.reply.status !== "committed"
            || entry.reply.revision !== current.revision || entry.reply.plan_sha256 !== change.sha256
            || entry.reply.project_sha256 !== current.sha256 || current.sha256 !== change.candidateSha256
            || current.revision !== change.base.revision + 1) {
            throw new AgentError("E_STALE_REVISION", "Project no longer matches the requested transaction");
        }
        return current;
    }

    try {
        signal.throwIfAborted();
        await localDirectory(metadata);
        await localDirectory(journalRoot);
        if (!await localDirectory(dirname(journal))) {
            const previous: unknown = JSON.parse(await readFile(journal, "utf8").catch(() => "{}"));
            if (object(previous) && previous.request_id === id && previous.prompt_sha256 === promptHash
                && previous.status === "succeeded" && revision(previous.revision)) return previous;
            throw new AgentError("E_REQUEST_REUSED", "Request ID already has a journal or an active transaction");
        }
        await atomicRecord(journal, record);
        ownsJournal = true;

        const validated = await validate(bounded(signal));
        const bytes = await readFile(projectFile);
        original = profileFrom(bytes);
        baseline = { revision: validated.project_revision, sha256: digest(bytes) };
        const oldSpeed = speedOf(original.settings.movement_speed ?? 1);
        const prior = await run(bounded(signal));
        before = playerEvidence(prior);
        if (before.revision !== baseline.revision || prior.result.movement_speed !== oldSpeed) {
            throw new AgentError("E_STALE_REVISION", "Project changed during initial verification");
        }
        const context = scopedContext(validated.result, prior.result.api, before.api_sha256, oldSpeed);
        const proposed = await propose({ model, taskId: requestHash, prompt, context, signal });
        record = { ...record, status: "proposed", provider: providerRecord(proposed.evidence), before };
        const choice = parseChange(proposed.change);
        if (choice.operation === "reject") {
            throw new AgentError("E_UNSUPPORTED", "Only the foundation.primitive movement speed can be changed");
        }
        const proposedSpeed = oldSpeed * choice.multiplier;
        record.diff = { "/settings/movement_speed": { before: oldSpeed, after: proposedSpeed } };
        await atomicRecord(journal, record);
        const speed = speedOf(proposedSpeed);
        const candidate = { ...original, settings: { ...original.settings, movement_speed: speed } };

        tempRoot = await realpath(tmpdir());
        work = await mkdtemp(join(tempRoot, "maha-ask-"));
        originalFile = join(work, "original.json");
        const candidateFile = join(work, "candidate.json");
        await writeFile(originalFile, bytes, { flag: "wx", mode: 0o600 });
        await atomicRecord(candidateFile, candidate);
        const planned = await plan(bounded(signal), work, "change", candidate, candidateFile, baseline);
        const preview = playerEvidence(await run(bounded(signal), ["--candidate", candidateFile]));
        const [x, y, z] = before.position;
        if (!sameRun(before, preview, baseline.revision, [x, y + speed - oldSpeed, z])
            || digest(await readFile(projectFile)) !== baseline.sha256) {
            throw new AgentError("E_CANDIDATE", "Candidate did not preserve the project and match the requested movement");
        }
        record = { ...record, status: "ready", plan_sha256: planned.sha256, candidate: preview };
        await atomicRecord(journal, record);
        signal.throwIfAborted();
        pending = planned;
        // The native transaction reports its committed revision before user cancellation is handled.
        committedRevision = await apply(AbortSignal.timeout(commandTimeoutMs), pending, nativeId);
        signal.throwIfAborted();
        const after = playerEvidence(await run(bounded(signal)));
        if (!sameRun(preview, after, committedRevision) || digest(await readFile(projectFile)) !== pending.candidateSha256) {
            throw new AgentError("E_CANDIDATE", "Restarted Player differs from the verified candidate");
        }
        const completed = { ...record, status: "succeeded", revision: committedRevision, after, journal };
        await atomicRecord(journal, completed);
        return completed;
    } catch (error) {
        let recovery: RecordValue = { status: "unapplied" };
        if (ownsJournal && before && baseline) {
            try {
                const recoverySignal = AbortSignal.timeout(commandTimeoutMs);
                let expected = baseline;
                const applied = pending && await checkReceipt(recoverySignal, pending, nativeId);
                if (applied && original && originalFile && work) {
                    committedRevision = applied.revision;
                    const rollback = await plan(recoverySignal, work, "rollback", original, originalFile, applied);
                    const rollbackId = "maha-ask-rollback:" + requestHash;
                    try {
                        await apply(recoverySignal, rollback, rollbackId);
                    } catch {
                        const restored = await checkReceipt(recoverySignal, rollback, rollbackId);
                        if (!restored) throw new AgentError("E_AGENT", "Rollback commit could not be confirmed");
                    }
                    expected = { revision: applied.revision + 1, sha256: rollback.candidateSha256 };
                }
                const verified = playerEvidence(await run(recoverySignal));
                if (!sameRun(before, verified, expected.revision) || digest(await readFile(projectFile)) !== expected.sha256) {
                    throw new AgentError("E_STALE_REVISION", "The original Player state could not be confirmed");
                }
                recovery = { status: applied ? "restored" : "unchanged", ...verified };
            } catch {
                recovery = { status: "needs_attention", applied_revision: committedRevision };
            }
        }
        if (error instanceof ProviderError && error.attempt) record.provider = providerRecord(error.attempt);
        const safe = { ...record, status: "failed", ...failure(error, signal), recovery,
            ...(ownsJournal ? { journal } : {}) };
        if (ownsJournal) await atomicRecord(journal, safe);
        return safe;
    } finally {
        if (work && tempRoot) {
            const resolved = await realpath(work).catch(() => undefined);
            if (resolved === work && dirname(resolved) === tempRoot) {
                await rm(resolved, { recursive: true, force: true, maxRetries: 2, retryDelay: 50 }).catch(() => {});
            }
        }
    }
}

async function readPrompt(): Promise<string> {
    const chunks: Buffer[] = [];
    let bytes = 0;
    for await (const chunk of process.stdin) {
        const buffer = Buffer.from(chunk);
        bytes += buffer.length;
        if (bytes > maxPromptLength * 4) throw new AgentError("E_ARGUMENT", "Movement request is too long");
        chunks.push(buffer);
    }
    return new TextDecoder("utf8", { fatal: true }).decode(Buffer.concat(chunks));
}

async function cancellationMarked(file: string): Promise<boolean> {
    try {
        await lstat(file);
        return true;
    } catch (error) {
        return !object(error) || error.code !== "ENOENT";
    }
}

export async function watchCancellation(file: string, stop: AbortController): Promise<() => void> {
    if (!isAbsolute(file)) throw new AgentError("E_ARGUMENT", "Cancellation file path must be absolute");
    if (await cancellationMarked(file)) stop.abort();
    let active = true;
    let checking = false;
    const timer = setInterval(async () => {
        if (!active || checking || stop.signal.aborted) return;
        checking = true;
        const cancelled = await cancellationMarked(file);
        checking = false;
        if (active && cancelled) stop.abort();
    }, 100).unref();
    return () => {
        active = false;
        clearInterval(timer);
    };
}

async function main() {
    const stop = new AbortController();
    const cancel = () => stop.abort();
    let stopWatching: (() => void) | undefined;
    process.once("SIGINT", cancel);
    process.once("SIGTERM", cancel);
    try {
        const { values } = parseArgs({ options: {
            cli: { type: "string" }, project: { type: "string" }, "request-id": { type: "string" },
            "cancel-file": { type: "string" },
        }, strict: true });
        const cancelFile = values["cancel-file"];
        if (cancelFile !== undefined) stopWatching = await watchCancellation(cancelFile, stop);
        stop.signal.throwIfAborted();
        const prompt = await readPrompt();
        if (cancelFile && await cancellationMarked(cancelFile)) stop.abort();
        stop.signal.throwIfAborted();
        const result = await requestChange({
            cli: values.cli ?? "", project: values.project ?? "", requestId: values["request-id"] ?? "",
            prompt, model: process.env.MAHA_CODEX_MODEL, signal: stop.signal,
        });
        console.log(JSON.stringify(result));
        if (result.status !== "succeeded") process.exitCode = 1;
    } catch (error) {
        console.log(JSON.stringify({ status: "failed", ...failure(error, stop.signal) }));
        process.exitCode = 1;
    } finally {
        stopWatching?.();
        process.off("SIGINT", cancel);
        process.off("SIGTERM", cancel);
    }
}

if (process.argv[1] && import.meta.filename === await realpath(process.argv[1])) await main();
