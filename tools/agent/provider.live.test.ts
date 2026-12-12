import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { test } from "node:test";
import { proposeChange } from "./provider.ts";

test("uses the existing ChatGPT login to obtain a Codex proposal and token usage", { timeout: 100_000 }, async context => {
    const taskId = randomUUID();
    const request = {
        taskId,
        prompt: "Double the movement speed of the primitive. This is the only change.",
        context: { profile: "foundation.primitive", movement_speed: 1 },
        signal: AbortSignal.timeout(95_000),
        timeoutMs: 90_000,
        model: process.env.MAHA_CODEX_MODEL?.trim() || undefined,
    };
    const result = await proposeChange(request);
    assert.deepEqual(result.change, { operation: "multiply_movement_speed", multiplier: 2 });
    assert.equal(result.evidence.task_id, taskId);
    assert.ok(result.evidence.thread_id);
    assert.ok(result.evidence.model);
    assert.ok(result.evidence.usage.input_tokens > 0 && result.evidence.usage.output_tokens > 0);
    context.diagnostic(JSON.stringify(result.evidence));
});
