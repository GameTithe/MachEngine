import assert from "node:assert/strict";
import { readFile, writeFile } from "node:fs/promises";
import { resolve } from "node:path";
import { test } from "node:test";
import type { CodexInvoker } from "./codex_process.ts";
import { parseAction, parseChange, proposeAction, proposeChange, ProviderError } from "./provider.ts";

const threadId = "0199679f-48d0-7611-8941-27cac84ca1bf";
const proposal = { operation: "multiply_movement_speed", multiplier: 2 };
const usage = { input_tokens: 24, cached_input_tokens: 4, output_tokens: 3 };

function request(signal = new AbortController().signal) {
    return {
        model: "gpt-6-luna",
        taskId: "test-task",
        prompt: "Double the speed",
        context: { movement_speed: 1 },
        signal,
    };
}

function events(...values: object[]) {
    return values.map(value => JSON.stringify(value)).join("\n") + "\n";
}

function login() {
    return { code: 0, stdout: "", stderr: "Logged in using ChatGPT\n" };
}

test("checks ChatGPT login and reads the proposal and actual usage from an isolated run", async () => {
    let calls = 0;
    const requestData = request();
    const execute: CodexInvoker = async (args, options) => {
        ++calls;
        if (calls === 1) {
            assert.ok(args.includes("login") && args.includes("status"));
            return login();
        }
        assert.ok(args.includes("exec") && args.includes("read-only") && args.includes("--ephemeral"));
        assert.ok(args.includes("--ignore-user-config") && args.includes("shell_tool"));
        assert.ok(args.includes('forced_login_method="chatgpt"') && args.includes('approval_policy="never"'));
        assert.ok(args.includes("gpt-6-luna"));
        assert.match(options.input ?? "", /Double the speed/);
        const schemaPath = resolve(options.cwd, args[args.indexOf("--output-schema") + 1]!);
        const schema = JSON.parse(await readFile(schemaPath, "utf8"));
        assert.equal(schema.additionalProperties, false);
        const outputPath = resolve(options.cwd, args[args.indexOf("--output-last-message") + 1]!);
        await writeFile(outputPath, JSON.stringify(proposal));
        return {
            code: 0,
            stderr: "",
            stdout: events(
                { type: "thread.started", thread_id: threadId },
                { type: "turn.started" },
                { type: "item.completed", item: { type: "agent_message", text: JSON.stringify(proposal) } },
                { type: "turn.completed", usage },
            ),
        };
    };
    const result = await proposeChange(requestData, execute);
    assert.equal(calls, 2);
    assert.deepEqual(result.change, proposal);
    assert.equal(result.evidence.task_id, requestData.taskId);
    assert.equal(result.evidence.thread_id, threadId);
    assert.equal(result.evidence.model, requestData.model);
    assert.equal(result.evidence.usage.input_tokens, usage.input_tokens);
    assert.equal(result.evidence.usage.output_tokens, usage.output_tokens);
});

test("requires ChatGPT login before spending model usage", async () => {
    let calls = 0;
    await assert.rejects(proposeChange(request(), async () => {
        ++calls;
        return { code: 0, stdout: "Logged in using an API key", stderr: "" };
    }), (error: unknown) => error instanceof ProviderError && error.code === "E_AUTH");
    assert.equal(calls, 1);
});

test("rejects changes outside the movement contract", () => {
    assert.deepEqual(parseChange({ operation: "reject", multiplier: null }), { operation: "reject", multiplier: null });
    for (const value of [
        { operation: "write_file", multiplier: 1 },
        { operation: "multiply_movement_speed", multiplier: 0.01 },
        { operation: "multiply_movement_speed", multiplier: Infinity },
        { operation: "multiply_movement_speed", multiplier: 2, path: "unrelated" },
    ]) {
        assert.throws(() => parseChange(value));
    }
});

const arena = {
    preset: "action.third_person.pbr", presets: ["action.third_person.pbr", "action.top_down.toon"],
    damage: { min: 1, max: 10000, default: 10, value: 15 },
};

test("uses the inspected preset choices and melee bounds for a single structured proposal", async () => {
    const proposal = { operation: "configure_action", preset: "action.top_down.toon", damage: 30 };
    const result = await proposeAction({ ...request(), context: arena, prompt: "탑다운 툰에 공격력 두 배" },
        async (args, options) => {
            if (args.includes("login")) return login();
            const input = JSON.parse(options.input!);
            assert.deepEqual(input.context, arena);
            assert.equal(input.task, "탑다운 툰에 공격력 두 배");
            const schema = JSON.parse(await readFile(resolve(options.cwd, args[args.indexOf("--output-schema") + 1]), "utf8"));
            assert.equal(schema.additionalProperties, false);
            assert.deepEqual(schema.required, ["operation", "preset", "damage"]);
            assert.deepEqual(schema.properties.preset.enum, [...arena.presets, null]);
            assert.equal(schema.properties.damage.minimum, 1);
            assert.equal(schema.properties.damage.maximum, 10000);
            await writeFile(resolve(options.cwd, args[args.indexOf("--output-last-message") + 1]), JSON.stringify(proposal));
            return { code: 0, stderr: "", stdout: events({ type: "thread.started", thread_id: threadId },
                { type: "turn.completed", usage }) };
        });
    assert.deepEqual(result.change, proposal);
    assert.equal(result.evidence.usage.output_tokens, usage.output_tokens);
});

test("rejects unknown presets, arbitrary paths, mixed rejections and invalid melee damage", () => {
    const proposal = { operation: "configure_action", preset: null, damage: 20 };
    for (const fields of [
        { operation: "reject" }, { operation: "run" }, { path: "script.luau" },
        { preset: "action.first_person.toon" }, { preset: "../other" }, { damage: null },
        { damage: -1 }, { damage: 1.25 }, { damage: 10001 }, { damage: "1" },
    ]) {
        assert.throws(() => parseAction({ ...proposal, ...fields }, arena),
            (e: unknown) => e instanceof ProviderError && e.code === "E_PROTOCOL");
    }
    assert.deepEqual(parseAction(proposal, arena), proposal);
    const reject = { operation: "reject", preset: null, damage: null };
    assert.deepEqual(parseAction(reject, arena), reject);
});

test("keeps known thread and usage on invalid output without retrying a completed turn", async () => {
    let turns = 0;
    await assert.rejects(proposeChange(request(), async (args, options) => {
        if (args.includes("login")) return login();
        ++turns;
        const outputPath = resolve(options.cwd, args[args.indexOf("--output-last-message") + 1]!);
        await writeFile(outputPath, '{"operation":"unknown","multiplier":2,"raw":"private-payload"}');
        return {
            code: 0,
            stderr: "private-stderr",
            stdout: events({ type: "thread.started", thread_id: threadId }, { type: "turn.completed", usage }),
        };
    }), (error: unknown) => {
        assert.ok(error instanceof ProviderError);
        assert.equal(error.code, "E_PROTOCOL");
        assert.equal(error.attempt?.thread_id, threadId);
        assert.equal(error.attempt?.usage?.output_tokens, usage.output_tokens);
        assert.doesNotMatch(JSON.stringify(error), /private-/);
        return true;
    });
    assert.equal(turns, 1);
});

test("does not retry a model that the ChatGPT session does not support", async () => {
    let turns = 0;
    await assert.rejects(proposeChange(request(), async args => {
        if (args.includes("login")) return login();
        ++turns;
        const message = "The 'test-model' model is not supported when using Codex with a ChatGPT account.";
        return {
            code: 1,
            stderr: "",
            stdout: events(
                { type: "thread.started", thread_id: threadId },
                { type: "error", message },
                { type: "turn.failed", error: { message } },
            ),
        };
    }), (error: unknown) => error instanceof ProviderError && error.code === "E_UNSUPPORTED");
    assert.equal(turns, 1);
});

test("distinguishes cancellation from a model timeout", async () => {
    const cancelled = new AbortController();
    cancelled.abort();
    const unused: CodexInvoker = async () => assert.fail("cancelled request launched a Codex process");
    await assert.rejects(proposeChange(request(cancelled.signal), unused),
        (error: unknown) => error instanceof ProviderError && error.code === "E_CANCELLED");

    const hung: CodexInvoker = async (args, options) => {
        if (args.includes("login")) return login();
        return new Promise((_, reject) => {
            options.signal.addEventListener("abort", () => reject(options.signal.reason), { once: true });
        });
    };
    const keepAlive = setTimeout(() => {}, 1500);
    try {
        await assert.rejects(proposeChange({ ...request(), timeoutMs: 30 }, hung),
            (error: unknown) => error instanceof ProviderError && error.code === "E_TIMEOUT");
    } finally {
        clearTimeout(keepAlive);
    }
});
