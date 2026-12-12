import { spawn, type ChildProcessWithoutNullStreams } from "node:child_process";
import { closeSync, openSync, readSync, statSync } from "node:fs";
import { delimiter, extname, isAbsolute, join } from "node:path";

const windows = process.platform === "win32";
const maxInputBytes = 4 * 1024 * 1024;
const maxOutputBytes = 4 * 1024 * 1024;
const maxOutputChunks = 65_536;
const outputDrainTimeoutMs = 2_000;
const stopTimeoutMs = 1_000;
const providerPrefix = /^(?:(?:MAHA|AZURE)_)*(?:OPENAI|CODEX|CHATGPT)_/i;
const providerSetting = /_(?:API_KEY(?:_FILE)?|TOKEN(?:_FILE)?|ENDPOINT|URI|URL|API_BASE|API_TYPE|API_VERSION|ORGANIZATION|ORG_ID|PROJECT|PROJECT_ID|MODEL_PROVIDER)$/i;

function isFullPath(path: string): boolean {
    return isAbsolute(path) && (!windows || /^(?:[A-Z]:[\\/]|[\\/]{2})/i.test(path));
}

function isFile(path: string): boolean {
    try {
        return statSync(path, { throwIfNoEntry: false })?.isFile() === true;
    } catch {
        return false;
    }
}

function isCodexNpmShim(path: string): boolean {
    if (!isFile(path)) return false;
    try {
        const fd = openSync(path, "r");
        try {
            const bytes = Buffer.alloc(4_096);
            const length = readSync(fd, bytes);
            return bytes.toString("utf8", 0, length).toLowerCase()
                .includes('"%dp0%\\node_modules\\@openai\\codex\\bin\\codex.js" %*');
        } finally {
            closeSync(fd);
        }
    } catch {
        return false;
    }
}

function resolveCodex(): string {
    const override = process.env.MAHA_CODEX_EXECUTABLE;
    if (override) {
        if (!isFullPath(override) || (windows && extname(override).toLowerCase() !== ".exe") || !isFile(override)) {
            throw new Error("MAHA_CODEX_EXECUTABLE must point to an absolute Codex executable.");
        }
        return override;
    }
    if (!windows) return "codex";

    const directories = (process.env.PATH ?? "").split(delimiter)
        .map((path) => path.trim().replace(/^"([^"]+)"$/, "$1"))
        .filter(isFullPath);
    const native = directories.map((path) => join(path, "codex.exe")).find(isFile);
    if (native) return native;

    const arch = process.arch;
    if (arch === "x64" || arch === "arm64") {
        const vendor = arch === "x64" ? "x86_64-pc-windows-msvc" : "aarch64-pc-windows-msvc";
        for (const path of directories) {
            const executable = join(path, "node_modules", "@openai", "codex", "node_modules", "@openai",
                "codex-win32-" + arch, "vendor", vendor, "bin", "codex.exe");
            if (isFile(executable) && isCodexNpmShim(join(path, "codex.cmd"))) return executable;
        }
    }
    throw new Error("Codex CLI executable was not found on PATH.");
}

function codexEnvironment(): NodeJS.ProcessEnv {
    return Object.fromEntries(Object.entries(process.env).filter(([name]) =>
        !providerPrefix.test(name) || !providerSetting.test(name)));
}

function cancelled(): DOMException {
    return new DOMException("Codex invocation was cancelled.", "AbortError");
}

export async function invokeCodex(args: readonly string[], options: {
    cwd: string;
    signal: AbortSignal;
    input?: string;
}): Promise<{ code: number | null; stdout: string; stderr: string }> {
    if (options.signal.aborted) throw cancelled();
    if (options.input !== undefined && Buffer.byteLength(options.input) > maxInputBytes) {
        throw new Error("Codex CLI input exceeded its byte limit.");
    }
    const executable = resolveCodex();

    return new Promise((resolve, reject) => {
        let child: ChildProcessWithoutNullStreams;
        try {
            child = spawn(executable, args, {
                cwd: options.cwd,
                env: codexEnvironment(),
                shell: false,
                windowsHide: true,
                stdio: ["pipe", "pipe", "pipe"],
            });
        } catch {
            reject(new Error("Codex CLI could not be started."));
            return;
        }

        const stdout: Buffer[] = [];
        const stderr: Buffer[] = [];
        let size = 0;
        let settled = false;
        let stdinFailed = false;
        let drainTimer: NodeJS.Timeout | undefined;
        const cleanup = () => {
            options.signal.removeEventListener("abort", abort);
            clearTimeout(drainTimer);
        };
        const fail = (error: Error) => {
            if (settled) return;
            settled = true;
            cleanup();
            stdout.length = 0;
            stderr.length = 0;
            child.stdin.destroy();
            child.stdout.destroy();
            child.stderr.destroy();
            if (child.pid === undefined || child.exitCode !== null || child.signalCode !== null) {
                reject(error);
                return;
            }
            const stopped = () => {
                clearTimeout(stopTimer);
                child.off("exit", stopped);
                child.unref();
                reject(error);
            };
            const stopTimer = setTimeout(stopped, stopTimeoutMs);
            child.once("exit", stopped);
            try {
                child.kill("SIGKILL");
            } catch {
                // The process may exit concurrently with cancellation.
            }
        };
        const abort = () => fail(cancelled());
        const append = (output: Buffer[], chunk: Buffer) => {
            if (settled) return;
            size += chunk.length;
            if (size > maxOutputBytes || stdout.length + stderr.length >= maxOutputChunks) {
                fail(new Error("Codex CLI output exceeded its byte limit."));
            } else {
                output.push(chunk);
            }
        };

        child.on("error", () => fail(new Error("Codex CLI process failed.")));
        child.stdin.on("error", () => { stdinFailed = true; });
        child.stdout.on("error", () => fail(new Error("Codex CLI output could not be read.")));
        child.stderr.on("error", () => fail(new Error("Codex CLI diagnostics could not be read.")));
        child.stdout.on("data", (chunk: Buffer) => append(stdout, chunk));
        child.stderr.on("data", (chunk: Buffer) => append(stderr, chunk));
        child.once("exit", () => {
            if (!settled) {
                drainTimer = setTimeout(() => fail(new Error("Codex CLI output did not close.")), outputDrainTimeoutMs);
            }
        });
        child.once("close", (code) => {
            if (settled) return;
            if (options.signal.aborted) {
                abort();
                return;
            }
            if (code === 0 && stdinFailed) {
                fail(new Error("Codex CLI input could not be written."));
                return;
            }
            settled = true;
            cleanup();
            resolve({
                code,
                stdout: Buffer.concat(stdout).toString("utf8"),
                stderr: Buffer.concat(stderr).toString("utf8"),
            });
        });

        options.signal.addEventListener("abort", abort, { once: true });
        if (options.signal.aborted) {
            abort();
        } else {
            child.stdin.end(options.input);
        }
    });
}

export type CodexInvoker = typeof invokeCodex;
