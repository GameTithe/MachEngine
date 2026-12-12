import { test } from "node:test";
import assert from "node:assert/strict";
import { parseChange, proposeChange, ProviderError } from "./provider.ts";

function request(signal = new AbortController().signal) {
    return { apiKey: "test-token", model: "test-model", taskId: "test", context: {},
        prompt: "double the speed", signal };
}

function complete(content = [{ type: "output_text",
    text: '{"operation":"multiply_movement_speed","multiplier":2}' }]) {
    return Response.json({
        status: "completed", id: "response-123", model: "test-model-1",
        output: [{ type: "message", content }],
        usage: { input_tokens: 10, output_tokens: 7 },
    }, { headers: { "x-request-id": "request-123" } });
}

test("strict proposal surface", () => {
    assert.throws(() => parseChange({ operation: "write_file", multiplier: 1 }));
    assert.throws(() => parseChange({ operation: "multiply_movement_speed", multiplier: Infinity }));
    assert.throws(() => parseChange({ operation: "multiply_movement_speed", multiplier: 2, path: "other" }));
});

test("collects usage and retries a transient rate limit once", async () => {
    let calls = 0;
    const result = await proposeChange(request(), async (url, init) => {
        assert.equal(url, "https://api.openai.com/v1/responses");
        assert.equal(init?.redirect, "error");
        const body = JSON.parse(String(init?.body));
        assert.equal(body.store, false);
        assert.equal(body.text.format.strict, true);
        return ++calls === 1 ? Response.json({}, { status: 429 }) : complete();
    });
    assert.equal(calls, 2);
    assert.equal(result.change.multiplier, 2);
    assert.equal(result.evidence.request_id, "request-123");
    assert.equal(result.evidence.client_request_id, "test-2");
    assert.equal(result.evidence.attempts, 2);
    assert.deepEqual(result.evidence.usage, { input_tokens: 10, output_tokens: 7 });
    assert.equal(JSON.stringify(result).includes("test-token"), false);
});

test("records usage for an unsupported or refused request", async () => {
    const invalid = await proposeChange(request(), async () => complete([{ type: "output_text",
        text: '{"operation":"reject","multiplier":null}' }]));
    const refused = await proposeChange(request(), async () => complete([{ type: "refusal", text: "no proposal" }]));
    for (const result of [invalid, refused]) {
        assert.deepEqual(result.change, { operation: "reject", multiplier: null });
        assert.equal(result.evidence.response_id, "response-123");
        assert.deepEqual(result.evidence.usage, { input_tokens: 10, output_tokens: 7 });
    }
});

test("does not retry auth errors or exhausted quota", async () => {
    for (const [status, expected, detail] of [[401, "E_AUTH", ""], [429, "E_QUOTA", "insufficient_quota"]] as const) {
        let calls = 0;
        await assert.rejects(proposeChange(request(), async () => {
            ++calls;
            return Response.json({ error: { code: detail } }, { status });
        }), (error: unknown) => {
            assert.ok(error instanceof ProviderError);
            assert.equal(error.code, expected);
            assert.equal(error.attempt?.client_request_id, "test-1");
            assert.equal(error.attempt?.attempts, 1);
            return true;
        });
        assert.equal(calls, 1);
    }
});

test("cancellation and timeout have distinct diagnostics", async () => {
    const fetchUntilAbort: typeof fetch = async (_, init) => new Promise((_, reject) => {
        init?.signal?.addEventListener("abort", () => reject(init.signal?.reason), { once: true });
    });
    const controller = new AbortController();
    const pending = proposeChange(request(controller.signal), fetchUntilAbort);
    controller.abort();
    await assert.rejects(pending, (e: unknown) => e instanceof ProviderError && e.code === "E_CANCELLED");
    const keepAlive = setTimeout(() => {}, 1000);
    try {
        await assert.rejects(proposeChange({ ...request(), timeoutMs: 5 }, fetchUntilAbort),
            (e: unknown) => e instanceof ProviderError && e.code === "E_TIMEOUT" &&
                e.attempt?.attempts === 1 && e.attempt?.client_request_id === "test-1");
    } finally {
        clearTimeout(keepAlive);
    }
});
