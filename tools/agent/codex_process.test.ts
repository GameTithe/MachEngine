import assert from "node:assert/strict";
import { test } from "node:test";
import { invokeCodex } from "./codex_process.ts";

test("passes arguments directly and excludes API credentials from the child environment", async () => {
    const overrides = {
        MAHA_CODEX_EXECUTABLE: process.execPath,
        OPENAI_API_KEY: "unit-test-api-key",
        CODEX_API_KEY: "unit-test-codex-key",
        OPENAI_BASE_URL: "https://unit-test-endpoint.invalid",
    };
    const old = Object.keys(overrides).map(key => [key, process.env[key]] as const);
    Object.assign(process.env, overrides);
    try {
        const marker = "test & echo shell | %OPENAI_API_KEY%";
        const code = [
            "process.stdout.write(JSON.stringify({",
            "input: process.argv[1],",
            "credentials: ['OPENAI_API_KEY', 'CODEX_API_KEY', 'OPENAI_BASE_URL'].some(key => key in process.env)",
            "}))",
        ].join("");
        const result = await invokeCodex(["-e", code, marker], {
            cwd: process.cwd(),
            signal: AbortSignal.timeout(5000),
        });
        assert.equal(result.code, 0);
        assert.deepEqual(JSON.parse(result.stdout), { input: marker, credentials: false });
    } finally {
        for (const [key, value] of old) {
            if (value === undefined) delete process.env[key];
            else process.env[key] = value;
        }
    }
});
