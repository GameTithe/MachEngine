import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import { fileURLToPath } from "node:url";

export async function app(file: string, id: string, args: string[], input = "") {
    const path = fileURLToPath(new URL(file, import.meta.url));
    const child = spawn(process.execPath, [path, "--pipe", id, ...args], {
        windowsHide: true, timeout: 10_000,
    });
    let stdout = "";
    let stderr = "";
    child.stdout.setEncoding("utf8").on("data", chunk => { stdout += chunk; });
    child.stderr.setEncoding("utf8").on("data", chunk => { stderr += chunk; });
    child.stdin.end(input);
    const [code] = await once(child, "close");
    assert.equal(stderr, "");
    assert(stdout.endsWith("\n"));
    return { code, rows: stdout.trimEnd().split("\n").map(row => JSON.parse(row)) };
}

export function rpc(id: number | undefined, method: string, params = {}) {
    return JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n";
}

export function tool(id: number, name: string, args = {}) {
    return rpc(id, "tools/call", { name, arguments: args });
}

export const init = (protocolVersion: string) => rpc(1, "initialize", {
    protocolVersion, capabilities: {}, clientInfo: { name: "test", version: "1" },
}) + rpc(undefined, "notifications/initialized");
