import { parseArgs } from "node:util";
import { isAbsolute } from "node:path";
import { reasoningEfforts } from "../agent/provider.ts";
import { AgentError } from "../agent/protocol.ts";
import { ask, failure } from "./assistant.ts";
import { editor, utf8 } from "./client.ts";
import { checkedQuery } from "./wiki/protocol.ts";
import { checkedCliAction, checkedJob, checkedLibrary, guard } from "./commands.ts";

async function stdin() {
    let bytes = 0;
    const chunks: Buffer[] = [];
    for await (const chunk of process.stdin) {
        bytes += chunk.length;
        if (bytes > 64 * 1024) throw new AgentError("E_ARGUMENT", "Standard input exceeds 64 KiB");
        chunks.push(chunk);
    }
    try {
        return utf8(Buffer.concat(chunks));
    } catch {
        throw new AgentError("E_ARGUMENT", "Expected UTF-8 input");
    }
}

function options() {
    const usage = new AgentError("E_ARGUMENT",
        "Expected --pipe ID state|commands|asset_library|screenshot|action|job|ask|wiki [--id UUID] [--revision N --context ID] [--model ID] [--effort LEVEL] [--image ABSOLUTE.png]");
    try {
        const { values, positionals } = parseArgs({
            options: { model: { type: "string" }, effort: { type: "string" },
                image: { type: "string", multiple: true },
                pipe: { type: "string" }, revision: { type: "string" }, context: { type: "string" }, id: { type: "string" } },
            allowPositionals: true,
        });
        const [op] = positionals;
        if (positionals.length !== 1) throw usage;
        const { pipe, revision, context, model, id } = values;
        const image = values.image?.[0];
        if (image !== undefined && (op !== "ask" || values.image?.length !== 1 ||
            !isAbsolute(image) || !/\.png$/i.test(image) ||
            (process.platform === "win32" && !/^[a-z]:[\\/]/i.test(image)))) throw usage;
        const effort = reasoningEfforts.find(level => level === values.effort);
        if (values.effort !== undefined && (op !== "ask" || !effort)) throw usage;
        if (op === "job" && !revision && !context && model === undefined) return { pipe, op, id: checkedJob({ id }) };
        if (id !== undefined || op === "job") throw usage;
        if (model !== undefined && (op !== "ask" || !/^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,95}$/.test(model))) throw usage;
        if (revision === undefined && context === undefined) return { pipe, op, model, effort, image };
        if (op !== "ask" || !revision || !/^\d+$/.test(revision) || !context) throw usage;
        return { pipe, op, model, effort, image, expected: guard({ revision: Number(revision), context }) };
    } catch {
        throw usage;
    }
}

async function run() {
    const { pipe, op, model, effort, image, expected, id } = options();
    const studio = editor(pipe ?? process.env.MAHA_STUDIO_PIPE);
    const stop = new AbortController();
    process.once("SIGINT", () => stop.abort());
    process.once("SIGTERM", () => stop.abort());
    if (op === "job" && id) return { ok: true, result: await studio({ op, id }, stop.signal) };
    if (op === "ask") {
        return ask(studio, { prompt: (await stdin()).trim(), expected, model, effort, image, signal: stop.signal });
    }
    if (op === "action" || op === "asset_library" || op === "wiki") {
        const input = op === "asset_library" && process.stdin.isTTY ? "{}" : await stdin();
        let data: unknown;
        try {
            data = op === "asset_library" && !input.trim() ? {} : JSON.parse(input);
        } catch {
            throw new AgentError("E_ARGUMENT", "Expected a JSON action on stdin");
        }
        const result = op === "wiki" ? await studio({ op, query: checkedQuery(data) }, stop.signal)
            : op === "asset_library" ? await studio({ ...checkedLibrary(data), op }, stop.signal)
            : await studio({ op, ...checkedCliAction(data) }, stop.signal);
        return { ok: true, result };
    }
    if (op === "state" || op === "commands" || op === "screenshot") {
        return { ok: true, result: await studio({ op }, stop.signal) };
    }
    throw new AgentError("E_ARGUMENT", "Unknown MachStudio operation");
}

const response = await run().catch(error => failure(error));
if (!response.ok) process.exitCode = 1;
process.stdout.write(JSON.stringify(response) + "\n");
