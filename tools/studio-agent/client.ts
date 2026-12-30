import { createConnection } from "node:net";
import { AgentError, object, type RecordValue } from "../agent/protocol.ts";
import { guard, type Action } from "./commands.ts";

const maxRequest = 64 * 1024;
const maxReply = 32 * 1024 * 1024;
export type Request = { op: "state" | "commands" | "screenshot" } | { op: "job"; id: string }
    | { op: "wiki"; query: RecordValue; expected_context?: string; expected_revision?: number }
    | ({ op: "asset_library" } & RecordValue) | ({ op: "action" } & Action);
export type Studio = (request: Request, signal?: AbortSignal) => Promise<RecordValue>;

export function pipeName(id: string | undefined): string {
    if (!id || !/^[A-Za-z0-9-]{1,96}$/.test(id)) {
        throw new AgentError("E_ARGUMENT", "Supply a local MachStudio session ID with --pipe");
    }
    return "\\\\.\\pipe\\MachStudio-" + id;
}

export function utf8(input: Buffer): string {
    return new TextDecoder("utf-8", { fatal: true }).decode(input);
}

function reply(bytes: Buffer, request: Request): RecordValue {
    const { op } = request;
    const invalid = new AgentError("E_PROTOCOL", "Unexpected MachStudio " + op + " response");
    let message: unknown;
    try {
        message = JSON.parse(utf8(bytes));
    } catch {
        throw invalid;
    }
    if (!object(message)) throw invalid;
    const { ok, error, result } = message;
    if (ok === false && object(error) && typeof error.code === "string"
        && /^[A-Z][A-Z0-9_]{0,63}$/.test(error.code) && typeof error.message === "string") {
        throw new AgentError(error.code, error.message.slice(0, 1024));
    }
    if (ok !== true || !object(result)) throw invalid;
    if (op === "state" || op === "action") guard(result);
    if (op === "action" && result.status !== "accepted" && result.status !== "succeeded") throw invalid;
    if (op === "commands" && !Array.isArray(result.commands)) throw invalid;
    if (op === "asset_library" && (!Array.isArray(result.assets) || !Array.isArray(result.queue)
        || !Array.isArray(result.styles) || !Number.isSafeInteger(result.revision))) throw invalid;
    if (op === "job" && (result.id !== request.id || typeof result.status !== "string" ||
        !["running", "cancelling", "cancelled", "failed", "succeeded"].includes(result.status) ||
        typeof result.cancellable !== "boolean" || (result.status !== "running" && result.cancellable))) throw invalid;
    if (op === "screenshot") {
        const { mimeType, data } = result;
        if (mimeType !== "image/png" || typeof data !== "string" || !data.startsWith("iVBORw0KGgo")
            || data.length < 60 || data.length % 4 !== 0 || Buffer.from(data, "base64").toString("base64") !== data) {
            throw invalid;
        }
    }
    return result;
}

// A failed connection after dispatch cannot establish whether a command ran.
// Never resubmit it automatically. A fresh state read reconciles the editor.
export function editor(id: string | undefined, timeoutMs = 15_000): Studio {
    const path = pipeName(id);
    return async (request, signal) => {
        const line = Buffer.from(JSON.stringify(request) + "\n");
        if (line.length > maxRequest) throw new AgentError("E_ARGUMENT", "Editor request is too large");
        const cancelled = new AgentError("E_CANCELLED", "Editor request cancelled");
        if (signal?.aborted) throw cancelled;
        return new Promise((resolve, reject) => {
            const socket = createConnection(path);
            let size = 0;
            let settled = false;
            const chunks: Buffer[] = [];
            const fail = (error: unknown) => {
                if (settled) return;
                settled = true;
                socket.destroy();
                reject(error);
            };
            const abort = () => fail(cancelled);
            const timer = setTimeout(() => fail(new AgentError("E_TIMEOUT", "MachStudio did not respond in time")), timeoutMs);
            signal?.addEventListener("abort", abort, { once: true });
            socket.on("connect", () => socket.write(line));
            socket.on("error", () => fail(new AgentError("E_STUDIO_UNAVAILABLE", "Check the running MachStudio session ID")));
            socket.on("close", () => {
                clearTimeout(timer);
                signal?.removeEventListener("abort", abort);
                if (!settled) reject(new AgentError("E_PROTOCOL", "MachStudio disconnected before the reply was complete"));
            });
            socket.on("data", (chunk: Buffer) => {
                size += chunk.length;
                if (size > maxReply || chunks.length >= 65536) {
                    fail(new AgentError("E_PROTOCOL", "MachStudio reply is too large"));
                    return;
                }
                chunks.push(chunk);
                const lf = chunk.indexOf(10);
                if (lf === -1) return;
                if (lf !== chunk.length - 1) {
                    fail(new AgentError("E_PROTOCOL", "Expected one MachStudio reply per connection"));
                    return;
                }
                try {
                    resolve(reply(Buffer.concat(chunks, size), request));
                    settled = true;
                    socket.destroy();
                } catch (error) {
                    fail(error);
                }
            });
        });
    };
}
