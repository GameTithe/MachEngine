import { randomUUID } from "node:crypto";
import { lstat, mkdir, mkdtemp, readFile, realpath, rename, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, isAbsolute, join, relative } from "node:path";
import { isDeepStrictEqual, parseArgs } from "node:util";
import { actionEvidence, inspectAction, isAction, selectAction, type Selection } from "./action.ts";
import { command, commands, digest, type PlannedChange, type Snapshot } from "./native.ts";
import { AgentError, hashString, object, revision, type Profile, type RecordValue, type Reply } from "./protocol.ts";
import { parseChange, proposeAction, proposeChange, ProviderError } from "./provider.ts";
import { gameWiki } from "./game_wiki.ts";

type AskOptions = {
    cli: string; project: string; requestId: string; prompt: string;
    model?: string; signal: AbortSignal; softwareDx12?: boolean; expectedRevision?: number;
};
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
const actionApplyTimeoutMs = 360_000;

function bounded(signal: AbortSignal): AbortSignal {
    return AbortSignal.any([signal, AbortSignal.timeout(commandTimeoutMs)]);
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
    if (!object(value) || !object(value.preset) || typeof value.preset.id !== "string"
        || (value.preset.id !== preset && !isAction(value.preset.id)) || !object(value.settings)) {
        throw new AgentError("E_UNSUPPORTED", "AgentHost requires foundation.primitive or a supported action profile");
    }
    return value as Profile;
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

export async function requestChange(options: AskOptions, execute = command, propose = proposeChange,
    configure = proposeAction): Promise<RecordValue> {
    const { requestId: id, prompt, model, signal, softwareDx12 = false, expectedRevision } = options;
    if (!/^[A-Za-z0-9_.-]{1,100}$/.test(id) || !prompt.trim() || prompt.length > maxPromptLength
        || (expectedRevision !== undefined && !revision(expectedRevision))) {
        return { status: "failed", code: "E_ARGUMENT", message: "Invalid request ID, prompt or revision" };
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
    const { engine, validate, snapshot, plan, apply, restartAction, checkReceipt } = commands(cli, root, softwareDx12, execute);
    const run = (runSignal: AbortSignal, extra: string[] = []) => engine(runSignal,
        "run", "--project", root, "--headless", "--ticks", String(ticks), "--reuse-native", ...extra);
    let record: RecordValue = { request_id: id, prompt_sha256: promptHash, status: "started",
        ...(softwareDx12 ? { software_dx12: true } : {}),
        ...(expectedRevision !== undefined ? { expected_revision: expectedRevision } : {}) };
    let ownsJournal = false;
    let tempRoot: string | undefined;
    let work: string | undefined;
    let before: PlayerEvidence | undefined;
    let actionBefore: Selection | undefined;
    let actionTarget: Selection | undefined;
    let originalFile: string | undefined;
    let original: Profile | undefined;
    let baseline: Snapshot | undefined;
    let pending: PlannedChange | undefined;
    let committedRevision: number | undefined;

    try {
        signal.throwIfAborted();
        await localDirectory(metadata);
        await localDirectory(journalRoot);
        if (!await localDirectory(dirname(journal))) {
            const previous: unknown = JSON.parse(await readFile(journal, "utf8").catch(() => "{}"));
            if (object(previous) && previous.request_id === id && previous.prompt_sha256 === promptHash
                && previous.expected_revision === expectedRevision && Boolean(previous.software_dx12) === softwareDx12
                && ((previous.status === "succeeded" && revision(previous.revision)) || previous.status === "failed")) {
                return previous;
            }
            throw new AgentError("E_REQUEST_REUSED", "Request ID already has a journal or an active transaction");
        }
        await atomicRecord(journal, record);
        ownsJournal = true;

        const validated = await validate(bounded(signal));
        if (expectedRevision !== undefined && validated.project_revision !== expectedRevision) {
            throw new AgentError("E_STALE_REVISION", "Project no longer matches the requested revision");
        }
        const bytes = await readFile(projectFile);
        original = profileFrom(bytes);
        baseline = await snapshot(validated.project_revision, bytes);
        tempRoot = await realpath(tmpdir());
        work = await mkdtemp(join(tempRoot, "maha-ask-"));
        originalFile = join(work, "original.json");
        await writeFile(originalFile, bytes, { flag: "wx", mode: 0o600 });
        let planned: PlannedChange;
        let preview: PlayerEvidence | undefined;
        const request = { model, taskId: requestHash, prompt, signal };
        const consult = gameWiki(root, original, baseline, prompt);
        let wiki: Awaited<ReturnType<NonNullable<typeof consult>>> | undefined;
        if (isAction(original.preset.id)) {
            const inspected = await engine(bounded(signal), "project", "inspect", "--project", root);
            const inspection = inspectAction(inspected, original, validated);
            actionBefore = inspection.current;
            const { preset, damage } = actionBefore;
            record = { ...record, status: "inspected", kind: "configuration",
                before: { revision: baseline.revision, preset, damage, profile_sha256: baseline.sha256,
                    lock_sha256: baseline.lock, scene_sha256: baseline.scene } };
            await atomicRecord(journal, record);
            wiki = await consult?.(inspected.result.parameters);
            const proposed = await configure({ ...request, context: wiki ?
                { ...inspection.context, wiki:wiki.context } : inspection.context });
            record = { ...record, status: "proposed", provider: providerRecord(proposed.evidence) };
            const { target, args } = selectAction(inspection, proposed.change);
            actionTarget = target;
            await atomicRecord(journal, record);
            planned = await plan(bounded(signal), work, "change", baseline, { original, current: actionBefore, target, args });
        } else {
            if (softwareDx12) throw new AgentError("E_ARGUMENT", "Software DX12 requires an action profile");
            const oldSpeed = speedOf(original.settings.movement_speed ?? 1);
            const prior = await run(bounded(signal));
            before = playerEvidence(prior);
            if (before.revision !== baseline.revision || prior.result.movement_speed !== oldSpeed) {
                throw new AgentError("E_STALE_REVISION", "Project changed during initial verification");
            }
            const context = scopedContext(validated.result, prior.result.api, before.api_sha256, oldSpeed);
            wiki = await consult?.();
            const proposed = await propose({ ...request, context: wiki ? { ...context, wiki:wiki.context } : context });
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
            const file = join(work, "candidate.json");
            await atomicRecord(file, candidate);
            planned = await plan(bounded(signal), work, "change", baseline, { candidate, file });
            preview = playerEvidence(await run(bounded(signal), ["--candidate", file]));
            const [x, y, z] = before.position;
            if (!sameRun(before, preview, baseline.revision, [x, y + speed - oldSpeed, z])
                || digest(await readFile(projectFile)) !== baseline.sha256) {
                throw new AgentError("E_CANDIDATE", "Candidate did not preserve the project and match the requested movement");
            }
            record.candidate = preview;
        }
        if (planned.diff) record.diff = planned.diff;
        if (wiki) {
            const notes = [wiki.context.notes,wiki.context.related].flatMap(value => Array.isArray(value) ? value : []);
            record.wiki = { digest:wiki.context.digest, supplied:notes.filter(object).map(note => note.id) };
        }
        record = { ...record, status: "ready", plan_sha256: planned.sha256,
            candidate_profile_sha256: planned.candidateSha256, candidate_lock_sha256: planned.lockSha256 };
        await atomicRecord(journal, record);
        await wiki?.recheck();
        signal.throwIfAborted();
        pending = planned;
        // The native transaction reports its committed revision before user cancellation is handled.
        const applied = await apply(AbortSignal.timeout(actionTarget ? actionApplyTimeoutMs : commandTimeoutMs), pending, nativeId);
        committedRevision = applied.project_revision;
        signal.throwIfAborted();
        let after;
        if (actionTarget) {
            const { player, build } = applied.result;
            if (!object(build)) throw new AgentError("E_PROTOCOL", "Verified action build receipt is missing");
            record.candidate = actionEvidence(player, actionTarget, committedRevision, softwareDx12, build);
            after = await restartAction(bounded(signal), work, actionTarget, committedRevision, build);
        } else {
            after = playerEvidence(await run(bounded(signal)));
            if (!preview || !sameRun(preview, after, committedRevision)) {
                throw new AgentError("E_CANDIDATE", "Restarted Player differs from the verified candidate");
            }
        }
        const current = await snapshot(committedRevision, await readFile(projectFile));
        if (current.sha256 !== pending.candidateSha256 || current.scene !== baseline.scene || current.lock !== pending.lockSha256) {
            throw new AgentError("E_STALE_REVISION", "Project changed during verification");
        }
        const completed = { ...record, status: "succeeded", revision: committedRevision, after, journal };
        await atomicRecord(journal, completed);
        return completed;
    } catch (error) {
        let recovery: RecordValue = { status: "unapplied" };
        if (ownsJournal && (before || (actionBefore && pending)) && baseline) {
            try {
                const recoverySignal = AbortSignal.timeout(actionBefore ? actionApplyTimeoutMs + commandTimeoutMs : commandTimeoutMs);
                let expected = baseline;
                const applied = pending && await checkReceipt(recoverySignal, pending, nativeId);
                if (applied && original && originalFile && work) {
                    committedRevision = applied.revision;
                    const rollback = await plan(recoverySignal, work, "rollback", applied, { candidate: original, file: originalFile });
                    const rollbackId = "maha-ask-rollback:" + requestHash;
                    try {
                        await apply(recoverySignal, rollback, rollbackId);
                    } catch {
                        const restored = await checkReceipt(recoverySignal, rollback, rollbackId);
                        if (!restored) throw new AgentError("E_AGENT", "Rollback commit could not be confirmed");
                    }
                    expected = { revision: applied.revision + 1, sha256: rollback.candidateSha256,
                        lock: rollback.lockSha256, scene: baseline.scene };
                }
                if (actionBefore && work) {
                    recovery = applied
                        ? { status: "restored", ...await restartAction(recoverySignal, work, actionBefore, expected.revision) }
                        : { status: "unchanged", revision: expected.revision };
                } else if (before) {
                    const verified = playerEvidence(await run(recoverySignal));
                    if (!sameRun(before, verified, expected.revision)) {
                        throw new AgentError("E_STALE_REVISION", "The original Player state could not be confirmed");
                    }
                    recovery = { status: applied ? "restored" : "unchanged", ...verified };
                }
                if (!isDeepStrictEqual(await snapshot(expected.revision, await readFile(projectFile)), expected)) {
                    throw new AgentError("E_STALE_REVISION", "The original Player state could not be confirmed");
                }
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
        if (bytes > maxPromptLength * 4) throw new AgentError("E_ARGUMENT", "Request is too long");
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
            "cancel-file": { type: "string" }, "software-dx12": { type: "boolean" },
            "expected-revision": { type: "string" },
        }, strict: true });
        const cancelFile = values["cancel-file"];
        const expected = values["expected-revision"];
        if (expected !== undefined && !/^\d+$/.test(expected)) throw new AgentError("E_ARGUMENT", "Invalid expected revision");
        if (cancelFile !== undefined) stopWatching = await watchCancellation(cancelFile, stop);
        stop.signal.throwIfAborted();
        const prompt = await readPrompt();
        if (cancelFile && await cancellationMarked(cancelFile)) stop.abort();
        stop.signal.throwIfAborted();
        const result = await requestChange({
            cli: values.cli ?? "", project: values.project ?? "", requestId: values["request-id"] ?? "",
            prompt, model: process.env.MAHA_CODEX_MODEL, signal: stop.signal,
            softwareDx12: values["software-dx12"], expectedRevision: expected === undefined ? undefined : Number(expected),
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
