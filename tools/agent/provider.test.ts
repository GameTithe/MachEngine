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
    const clientIds: Array<string | null> = [];
    const result = await proposeChange(request(), async (url, init) => {
        assert.equal(url, "https://api.openai.com/v1/responses");
        assert.equal(init?.redirect, "error");
        const body = JSON.parse(String(init?.body));
        assert.equal(body.store, false);
        assert.equal(body.text.format.strict, true);
        clientIds.push(new Headers(init?.headers).get("x-client-request-id"));
        return clientIds.length === 1 ? Response.json({}, {
            status: 429, headers: { "x-request-id": "rate-123", "Retry-After": "0" },
        }) : complete();
    });
    assert.equal(clientIds.length, 2);
    assert.equal(result.change.multiplier, 2);
    assert.equal(result.evidence.task_id, "test");
    assert.equal(result.evidence.request_id, "request-123");
    assert.match(result.evidence.client_request_id, /^test-2-/);
    assert.equal(result.evidence.attempts, 2);
    assert.deepEqual(result.evidence.request_attempts, [
        { client_request_id: clientIds[0], request_id: "rate-123", http_status: 429 },
        { client_request_id: clientIds[1], request_id: "request-123", http_status: 200 },
    ]);
    assert.deepEqual(result.evidence.usage, { input_tokens: 10, output_tokens: 7 });
    assert.equal(JSON.stringify(result).includes("test-token"), false);
});

test("keeps the retry bound for persistent rate limits and overload", async () => {
    for (const [status, expected] of [[429, "E_RATE"], [503, "E_NETWORK"]] as const) {
        let calls = 0;
        await assert.rejects(proposeChange(request(), async () => {
            ++calls;
            return Response.json({}, { status, headers: { "Retry-After": "30", "retry-after-ms": "0" } });
        }), (error: unknown) => {
            assert.ok(error instanceof ProviderError);
            assert.equal(error.code, expected);
            assert.equal(error.attempt?.attempts, 2);
            assert.deepEqual(error.attempt?.request_attempts?.map(attempt => attempt.http_status), [status, status]);
            return true;
        });
        assert.equal(calls, 2);
    }
});

test("does not retry earlier than Retry-After when it exceeds the shared deadline", async () => {
    for (const after of ["30", new Date(Date.now() + 60_000).toUTCString()]) {
        let calls = 0;
        await assert.rejects(proposeChange({ ...request(), timeoutMs: 2_000 }, async () => {
            ++calls;
            return Response.json({}, { status: 429, headers: { "Retry-After": after } });
        }), (error: unknown) => {
            assert.ok(error instanceof ProviderError);
            assert.equal(error.code, "E_TIMEOUT");
            assert.equal(error.attempt?.attempts, 1);
            return true;
        });
        assert.equal(calls, 1);
    }
});

test("client request IDs are unique even if the same task is proposed again", async () => {
    const first = await proposeChange(request(), async () => complete());
    const second = await proposeChange(request(), async () => complete());
    assert.equal(first.evidence.task_id, second.evidence.task_id);
    assert.notEqual(first.evidence.client_request_id, second.evidence.client_request_id);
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

test("keeps available response evidence when output is incomplete", async () => {
    await assert.rejects(proposeChange(request(), async () => Response.json({
        status: "incomplete", id: "incomplete-response", model: "resolved-model",
        incomplete_details: { reason: "provider-private-reason" },
        usage: { input_tokens: 10, output_tokens: -1, other: "provider-private-usage" },
    }, { headers: { "x-request-id": "incomplete-request" } })), (error: unknown) => {
        assert.ok(error instanceof ProviderError);
        assert.equal(error.code, "E_PROTOCOL");
        assert.equal(error.attempt?.response_id, "incomplete-response");
        assert.equal(error.attempt.request_id, "incomplete-request");
        assert.equal(error.attempt.model, "resolved-model");
        assert.deepEqual(error.attempt.usage, { input_tokens: 10 });
        assert.doesNotMatch(error.message + JSON.stringify(error.attempt), /provider-private-|test-token/);
        return true;
    });
});

test("keeps response evidence when a completed proposal fails validation", async () => {
    await assert.rejects(proposeChange(request(), async () => complete([{
        type: "output_text",
        text: '{"operation":"multiply_movement_speed","multiplier":99,"path":"provider-private-proposal"}',
    }])), (error: unknown) => {
        assert.ok(error instanceof ProviderError);
        assert.equal(error.code, "E_PROTOCOL");
        assert.equal(error.attempt?.response_id, "response-123");
        assert.equal(error.attempt.request_id, "request-123");
        assert.equal(error.attempt.model, "test-model-1");
        assert.deepEqual(error.attempt.usage, { input_tokens: 10, output_tokens: 7 });
        assert.doesNotMatch(error.message + JSON.stringify(error.attempt), /provider-private-|test-token/);
        return true;
    });
});

test("does not retry auth errors or exhausted quota", async () => {
    for (const [status, expected, detail] of [
        [401, "E_AUTH", {}], [403, "E_AUTH", {}],
        [429, "E_QUOTA", { code: "insufficient_quota" }],
        [429, "E_QUOTA", { type: "billing_hard_limit_reached", code: null }],
    ] as const) {
        let calls = 0;
        await assert.rejects(proposeChange(request(), async () => {
            ++calls;
            return Response.json({ error: { ...detail, message: "provider-private-error" } }, { status });
        }), (error: unknown) => {
            assert.ok(error instanceof ProviderError);
            assert.equal(error.code, expected);
            assert.match(error.attempt?.client_request_id ?? "", /^test-1-/);
            assert.equal(error.attempt?.attempts, 1);
            assert.doesNotMatch(error.message + JSON.stringify(error.attempt), /provider-private-error|test-token/);
            return true;
        });
        assert.equal(calls, 1);
    }
});

test("distinguishes permanent request errors from network failures without retrying", async () => {
    for (const [status, code] of [[400, "E_PROTOCOL"], [404, "E_UNSUPPORTED"], [422, "E_PROTOCOL"]] as const) {
        let calls = 0;
        await assert.rejects(proposeChange(request(), async () => {
            ++calls;
            return Response.json({ error: { message: "provider-private-request" } }, {
                status, headers: { "x-request-id": "rejected-request", "Retry-After": "0" },
            });
        }), (error: unknown) => {
            assert.ok(error instanceof ProviderError);
            assert.equal(error.code, code);
            assert.equal(error.attempt?.attempts, 1);
            assert.equal(error.attempt.request_id, "rejected-request");
            assert.equal(error.attempt.request_attempts?.[0].http_status, status);
            assert.doesNotMatch(error.message + JSON.stringify(error.attempt), /provider-private-|test-token/);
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
                e.attempt?.attempts === 1 && e.attempt?.client_request_id.startsWith("test-1-"));
    } finally {
        clearTimeout(keepAlive);
    }
});

test("does not expose raw request and response material on protocol or network failure", async () => {
    const subject = { ...request(), prompt: "private-prompt", context: { source: "private-source" } };
    const script: Array<[typeof fetch, string]> = [
        [async () => complete([{ type: "output_text", text: "provider-private-result" }]), "E_PROTOCOL"],
        [async () => { throw new TypeError("Network private-error includes test-token"); }, "E_NETWORK"],
    ];
    for (const [fetchImpl, code] of script) {
        await assert.rejects(proposeChange(subject, fetchImpl), (error: unknown) => {
            assert.ok(error instanceof ProviderError);
            assert.equal(error.code, code);
            assert.doesNotMatch(error.message + JSON.stringify(error.attempt), /private-|test-token/);
            return true;
        });
    }
});
