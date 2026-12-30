import { spawn } from "node:child_process";
import { createHash, randomUUID } from "node:crypto";
import { readFile } from "node:fs/promises";
import { join } from "node:path";
import { isDeepStrictEqual } from "node:util";
import { actionEvidence, checkActionPlan, type Selection } from "./action.ts";
import { AgentError, hashString, object, revision, type Profile, type RecordValue, type Reply } from "./protocol.ts";

export type Snapshot = { revision: number; sha256: string; lock: string | null; scene: string | null };
export type PlannedChange = {
    file: string; sha256: string; candidateSha256: string; base: Snapshot; lockSha256: string; diff?: RecordValue;
};
type PlanInput = { candidate: Profile; file: string }
    | { original: Profile; current: Selection; target: Selection; args: string[] };

const secretEnvironment = /^(?:(?:MAHA|AZURE)_)*(?:OPENAI|CODEX|CHATGPT)_(?:[A-Z\d]+_)*(?:API_KEY(?:_FILE)?|TOKEN(?:_FILE)?)$/i;

export function digest(bytes: string | Buffer): string {
    return createHash("sha256").update(bytes).digest("hex");
}

async function fileHash(path: string): Promise<string | null> {
    try {
        return digest(await readFile(path));
    } catch (error) {
        if (object(error) && error.code === "ENOENT") return null;
        throw error;
    }
}

export async function command(cli: string, cwd: string, signal: AbortSignal, args: string[]): Promise<Reply> {
    signal.throwIfAborted();
    const env = Object.fromEntries(Object.entries(process.env).filter(([name]) => !secretEnvironment.test(name)));
    // The parent publishes final evidence only after it has verified the edit or completed recovery.
    env.MAHA_AGENT_TRANSACTION = "1";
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

export function commands(cli: string, root: string, softwareDx12: boolean, execute = command) {
    const projectFile = join(root, "project.maha.json");
    const metadata = join(root, ".maha");
    const engine = (runSignal: AbortSignal, ...args: string[]) => execute(cli, root, runSignal, args);
    const validate = (runSignal: AbortSignal) => engine(runSignal, "project", "validate", "--project", root);
    const snapshot = async (revision: number, bytes: Buffer): Promise<Snapshot> => ({
        revision, sha256: digest(bytes), lock: await fileHash(join(root, "modules.lock.json")),
        scene: await fileHash(join(root, "primitive.scene.json")),
    });
    const software = softwareDx12 ? ["--software-dx12"] : [];

    async function plan(runSignal: AbortSignal, directory: string, name: string, base: Snapshot,
        input: PlanInput): Promise<PlannedChange> {
        // Keep native JSON number representations intact so the engine can verify its plan hash.
        const file = join(directory, name + ".plan.json");
        const args = "candidate" in input ? ["--candidate", input.file] : input.args;
        const response = await engine(runSignal, "profile", "plan", "--project", root, ...args, "--output-plan", file);
        const value = response.result;
        if (response.project_revision !== base.revision || value.base_profile_sha256 !== base.sha256
            || value.base_lock_sha256 !== base.lock || value.base_scene_sha256 !== base.scene) {
            throw new AgentError("E_STALE_REVISION", "Project changed since the proposal was prepared");
        }
        if (value.status !== "ready" || value.base_revision !== base.revision
            || !hashString(value.plan_sha256) || !hashString(value.candidate_profile_sha256) || !hashString(value.candidate_lock_sha256)
            || !isDeepStrictEqual(value, JSON.parse(await readFile(file, "utf8")))) {
            throw new AgentError("E_PROTOCOL", "Engine did not return the requested plan");
        }
        let diff;
        if ("candidate" in input) {
            if (!isDeepStrictEqual(value.candidate, input.candidate) || value.target_profile !== input.candidate.preset.id
                || (value.target_profile === "foundation.primitive" && (value.base_profile !== "foundation.primitive"
                    || value.minimum_reload_class_at_phase2 !== "session"
                    || ![value.added_modules, value.removed_modules, value.binding_changes]
                        .every(entries => Array.isArray(entries) && entries.length === 0)))) {
                throw new AgentError("E_PERMISSION", "Engine plan exceeds the requested settings change");
            }
        } else {
            diff = checkActionPlan(value, input.original, input.current, input.target);
        }
        return { file, diff, sha256: value.plan_sha256, candidateSha256: value.candidate_profile_sha256, base,
            lockSha256: value.candidate_lock_sha256 };
    }

    async function apply(runSignal: AbortSignal, change: PlannedChange, requestId: string): Promise<Reply> {
        const reply = await engine(runSignal, "change", "apply", "--project", root,
            "--plan", change.file, "--request-id", requestId, "--expected-revision", String(change.base.revision), ...software);
        if (reply.project_revision !== change.base.revision + 1 || reply.result.revision !== reply.project_revision
            || reply.result.status !== "committed" || reply.result.request_id !== requestId
            || reply.result.plan_sha256 !== change.sha256 || reply.result.project_sha256 !== change.candidateSha256
            || reply.result.lock_sha256 !== change.lockSha256) {
            throw new AgentError("E_PROTOCOL", "Engine did not acknowledge the expected transaction");
        }
        return reply;
    }

    async function restartAction(runSignal: AbortSignal, directory: string, selection: Selection,
        expected: number, build?: unknown) {
        // Headless hardware runs skip DX12 entirely unless a frame is requested.
        const capture = join(directory, randomUUID() + ".bmp");
        const reply = await engine(runSignal, "run", "--project", root, "--headless", "--ticks", "2",
            "--capture", capture, ...software);
        if (reply.project_revision !== expected) throw new AgentError("E_STALE_REVISION", "Action project changed during restart");
        const frame = await readFile(capture).catch(() => undefined);
        if (!frame || frame.length <= 54 || frame.toString("ascii", 0, 2) !== "BM") {
            throw new AgentError("E_CANDIDATE", "Restarted Player did not capture the DX12 frame");
        }
        return actionEvidence(reply.result, selection, expected, softwareDx12, build);
    }

    async function checkReceipt(runSignal: AbortSignal, change: PlannedChange, requestId: string) {
        const validated = await validate(runSignal);
        const current = await snapshot(validated.project_revision, await readFile(projectFile));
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
            || entry.reply.lock_sha256 !== change.lockSha256 || current.lock !== change.lockSha256
            || current.scene !== change.base.scene
            || current.revision !== change.base.revision + 1) {
            throw new AgentError("E_STALE_REVISION", "Project no longer matches the requested transaction");
        }
        return current;
    }

    return { engine, validate, snapshot, plan, apply, restartAction, checkReceipt };
}
