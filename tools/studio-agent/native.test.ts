import assert from "node:assert/strict";
import { test } from "node:test";
import { guard } from "./commands.ts";
import { app, init, tool } from "./test_client.ts";

test("running MachStudio exposes its scene, controls, catalogue, pixels and context guard", async () => {
    const id = process.env.MAHA_STUDIO_PIPE;
    assert(id, "Set MAHA_STUDIO_PIPE to a running MachStudio session with a project open");
    const cli = await app("cli.ts", id, ["state"]);
    assert.equal(cli.code, 0, JSON.stringify(cli.rows[0].error));
    const { result } = cli.rows[0];
    const { expected_revision } = guard(result);
    assert(Array.isArray(result.scene.entities));
    assert(Array.isArray(result.controls) && result.controls.length > 0);
    assert.equal(typeof result.panels.inspector.visible, "boolean");
    const invalid = { expected_revision, expected_context: "stale-smoke-context", command: { op: "select", entity: result.selected } };
    const mcp = await app("mcp.ts", id, [], init("2025-11-25") + tool(2, "studio_state")
        + tool(3, "studio_commands") + tool(4, "studio_screenshot") + tool(5, "studio_action", invalid));
    assert.equal(mcp.code, 0);
    const [, state, catalogue, image, stale] = mcp.rows.map(row => row.result);
    assert.deepEqual(guard(state.structuredContent), guard(result));
    assert(catalogue.structuredContent.commands.length > 0);
    assert.equal(image.content[0].mimeType, "image/png");
    const png = Buffer.from(image.content[0].data, "base64");
    assert.equal(png.subarray(0, 8).toString("hex"), "89504e470d0a1a0a");
    assert(png.readUInt32BE(16) > 0 && png.readUInt32BE(20) > 0);
    assert.equal(png.subarray(-8, -4).toString(), "IEND");
    assert.equal(stale.isError, true);
    assert.equal(JSON.parse(stale.content[0].text).code, "E_STALE_CONTEXT");
});
