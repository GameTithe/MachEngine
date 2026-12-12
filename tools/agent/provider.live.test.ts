import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { test } from "node:test";
import { proposeChange } from "./provider.ts";

test("OpenAI returns a traced proposal and token usage", { timeout: 60_000 }, async (context) => {
    const apiKey = process.env.MAHA_OPENAI_API_KEY?.trim() || process.env.OPENAI_API_KEY?.trim();
    const model = process.env.MAHA_OPENAI_MODEL?.trim();
    assert.ok(apiKey && model, "Set MAHA_OPENAI_MODEL and OPENAI_API_KEY or MAHA_OPENAI_API_KEY");

    const taskId = randomUUID();
    const result = await proposeChange({
        apiKey,
        model,
        taskId,
        prompt: "Double the movement speed of the primitive. This is the only change.",
        context: { profile: "foundation.primitive", movement_speed: 1 },
        signal: AbortSignal.timeout(50_000),
        timeoutMs: 45_000,
    });

    assert.deepEqual(result.change, { operation: "multiply_movement_speed", multiplier: 2 });
    assert.ok(result.evidence.request_id);
    assert.ok(result.evidence.response_id);
    assert.ok(result.evidence.model);
    assert.ok(result.evidence.client_request_id.startsWith(taskId + "-"));
    assert.ok(result.evidence.usage.input_tokens > 0 && result.evidence.usage.output_tokens > 0);
    context.diagnostic(JSON.stringify({ task_id: taskId, provider: result.evidence }));
});
