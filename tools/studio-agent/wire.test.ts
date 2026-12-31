import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { createServer, type Socket } from "node:net";
import { resolve } from "node:path";
import { test, type TestContext } from "node:test";
import { app, init, rpc, tool } from "./test_client.ts";
import { editor, pipeName, type Request } from "./client.ts";
import { guard } from "./commands.ts";

const state = { revision: 12, context: "session-23", project: "모험", selected: null };
const commands = { commands: [{ op: "save", description: "저장" }] };
const library = { revision: 3, assets: [], queue: [], styles: [] };
const screenshot = {
    mimeType: "image/png",
    data: "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+Xzf0AAAAASUVORK5CYII=",
};
const accepted = { status: "accepted", job: "7", revision: state.revision, context: "session-24" };
const job = { id: accepted.job, status: "running", cancellable: true };
const action = { ...guard(state), command: { op: "save" } };
const stale = { code: "E_STALE_CONTEXT", message: "문맥이 변경되었습니다." };

test("CLI job reads only the requested session job UUID", async t => {
    const uuid = randomUUID();
    const { id, requests } = await pipe(t, socket =>
        socket.end(JSON.stringify({ ok:true, result:{ ...job, id:uuid } }) + "\n"));
    const reply = await app("cli.ts", id, ["job", "--id", uuid]);
    assert.equal(reply.rows[0].result.id, uuid);
    assert.equal((await app("cli.ts", id, ["job", "--id", "../file"])).code, 1);
    assert.deepEqual(requests, [{ op:"job", id:uuid }]);
});

test("compose MCP entry point and job report cannot be used as an unguarded editor action", async t => {
    const uuid = randomUUID();
    const { id, requests } = await pipe(t);
    const command = { op:"compose", entity:uuid, request_id:randomUUID(), expected_sha256:"1".repeat(64),
        avatar:{method:"atlas",primary:"#12ffaa",secondary:"#eeeeca",accent:"#331259"},weapon:null,
        motion:null,props:[],effects:[],source:null,allow_art:false };
    const {rows} = await app("mcp.ts",id,[],init("2025-11-25")
        + tool(2,"studio_compose",action)
        + tool(3,"studio_compose",{...guard(state),command})
        + tool(4,"studio_job",{id:uuid})
        + tool(5,"studio_job",{id:"../../file"}));
    assert.equal(rows[1].result.isError,true);
    assert.equal(rows[2].result.structuredContent.status,"accepted");
    assert.equal(rows[3].result.isError,true); // The test server returned a different job ID.
    assert.equal(rows[4].result.isError,true);
    assert.deepEqual(requests.map(r=>r.op),["state","action","job"]);
    assert.deepEqual(requests[1],{op:"action",...guard(state),command});
});

async function pipe(t: TestContext, custom?: (socket: Socket, request: Request) => void) {
    const id = randomUUID();
    const sockets = new Set<Socket>();
    const requests: Request[] = [];
    const server = createServer(socket => {
        sockets.add(socket);
        socket.on("close", () => sockets.delete(socket));
        socket.on("error", () => {});
        socket.setEncoding("utf8");
        let line = "";
        socket.on("data", chunk => {
            line += chunk;
            if (!line.endsWith("\n")) return;
            const request = JSON.parse(line) as Request;
            requests.push(request);
            if (custom) return custom(socket, request);
            const result = { state, commands, screenshot, job, action: accepted, asset_library: library,
                wiki: { hits: [{ id: "전투", title: "전투" }] } }[request.op];
            const reply = request.op === "action" && request.expected_context !== state.context
                ? { ok: false, error: stale } : { ok: true, result };
            socket.end(JSON.stringify(reply) + "\n");
        });
    });
    server.listen(pipeName(id));
    await once(server, "listening");
    t.after(async () => {
        for (const socket of sockets) socket.destroy();
        const closed = once(server, "close");
        server.close();
        await closed;
    });
    return { id, requests };
}

test("one local session per client, with no remote hosts or arbitrary pipe paths", async () => {
    for (const id of ["", "../session", "other\\name", "\\\\server\\pipe\\test", "x".repeat(97), undefined]) {
        assert.throws(() => editor(id), { code: "E_ARGUMENT" });
    }
    await assert.rejects(editor(randomUUID())({ op: "state" }), { code: "E_STUDIO_UNAVAILABLE" });
});

test("job queries bind a reply to the requested operation and validate its lifecycle", async t => {
    const { id, requests } = await pipe(t);
    const studio = editor(id);
    assert.deepEqual(await studio({ op: "job", id: job.id }), job);
    await assert.rejects(studio({ op: "job", id: "different" }), { code: "E_PROTOCOL" });
    assert.equal(requests.length, 2);
    for (const data of [{ status: "unknown" }, { status: "cancelled" }, { cancellable: "yes" }]) {
        const malformed = await pipe(t, socket => socket.end(JSON.stringify({ ok: true, result: { ...job, ...data } }) + "\n"));
        await assert.rejects(editor(malformed.id)({ op: "job", id: job.id }), { code: "E_PROTOCOL" });
    }
});

test("the pipe reader assembles UTF-8 split mid-character", async t => {
    const { id } = await pipe(t, socket => {
        const data = Buffer.from(JSON.stringify({ ok: true, result: state }) + "\r\n");
        const cut = data.indexOf("모") + 1;
        socket.write(data.subarray(0, cut));
        setImmediate(() => socket.end(data.subarray(cut)));
    });
    assert.deepEqual(await editor(id)({ op: "state" }), state);
});

test("timeouts, aborts, truncated replies and malformed results neither hang nor retry", async t => {
    const { id, requests } = await pipe(t, socket => {
        const replies = [
            "bad\n", "{}", '{"ok":true,"result":{}}\n', '{}\n{}\n',
            '{"ok":true,"result":{"mimeType":"image/png","data":"not-a-png"}}\n',
            '{"ok":true,"result":{"status":"unknown","revision":12,"context":"id"}}\n',
        ];
        const next = replies[requests.length - 1];
        if (next) socket.end(next);
    });
    const studio = editor(id);
    for (const op of ["state", "state", "state", "state", "screenshot"] as const) {
        await assert.rejects(studio({ op }), { code: "E_PROTOCOL" });
    }
    await assert.rejects(studio({ op: "action", ...action }), { code: "E_PROTOCOL" });
    await assert.rejects(editor(id, 100)({ op: "action", ...action }), { code: "E_TIMEOUT" });
    await assert.rejects(studio({ op: "state" }, AbortSignal.abort()), { code: "E_CANCELLED" });
    assert.equal(requests.length, 7);
});

test("CLI emits one JSON envelope and refuses malformed or stale IPC commands", async t => {
    const { id, requests } = await pipe(t);
    const read = await app("cli.ts", id, ["state"]);
    assert.deepEqual(read, { code: 0, rows: [{ ok: true, result: state }] });
    const write = await app("cli.ts", id, ["action"], JSON.stringify(action));
    assert.deepEqual(write, { code: 0, rows: [{ ok: true, result: accepted }] });
    const rejected = await app("cli.ts", id, ["action"], JSON.stringify({ ...action, expected_context: "old" }));
    assert.deepEqual(rejected, { code: 1, rows: [{ ok: false, error: stale }] });
    for (const input of ["private data", '{"command":{"op":"save"}}', " ".repeat(65537)]) {
        const invalid = await app("cli.ts", id, ["action"], input);
        assert.equal(invalid.code, 1);
        assert.equal(invalid.rows[0].error.code, "E_ARGUMENT");
        assert(!JSON.stringify(invalid.rows).includes("private data"));
    }
    const early = await app("cli.ts", id, ["ask", "--revision", "11", "--context", "old"], "상자를 옮겨 줘");
    assert.equal(early.rows[0].error.code, "E_STALE_REVISION");
    assert.deepEqual(requests, [
        { op: "state" }, { op: "action", ...action },
        { op: "action", ...action, expected_context: "old" }, { op: "state" },
    ]);
});

test("CLI accepts model and reasoning options only on ask and retains its revision guard", async t => {
    const { id, requests } = await pipe(t);
    for (const args of [["ask", "--model=--help"], ["ask", "--model", "a bad id"], ["ask", "--model", "a".repeat(97)],
        ["state", "--model", "example-1"], ["state", "--effort", "low"], ["ask", "--effort=--help"],
        ["ask", "--effort", "invalid"], ["ask", "--effort="]]) {
        const result = await app("cli.ts", id, args, "현재 선택은?");
        assert.equal(result.rows[0].error.code, "E_ARGUMENT");
    }
    assert.equal(requests.length, 0);
    const stale = await app("cli.ts", id, ["ask", "--model", "example-1.2_test", "--effort", "persistent",
        "--revision", "11", "--context", "old"], "현재 선택은?");
    assert.equal(stale.rows[0].error.code, "E_STALE_REVISION");
    assert.deepEqual(requests, [{ op: "state" }]);
});

test("CLI accepts just one explicit PNG for ask and checks guards before reading it", async t => {
    const { id, requests } = await pipe(t);
    const image = resolve("없는 파일.png");
    for (const args of [["state", "--image", image], ["ask", "--image", "relative.png"],
        ["ask", "--image", image + ".txt"], ["ask", "--image", image, "--image", image]]) {
        const result = await app("cli.ts", id, args, "첨부한 그림을 설명해 줘");
        assert.equal(result.rows[0].error.code, "E_ARGUMENT");
    }
    assert.deepEqual(requests, []);
    const stale = await app("cli.ts", id, ["ask", "--image", image, "--revision", "11", "--context", "old"], "설명해 줘");
    assert.equal(stale.rows[0].error.code, "E_STALE_REVISION");
    const missing = await app("cli.ts", id, ["ask", "--image", image], "설명해 줘");
    assert.equal(missing.rows[0].error.code, "E_ARGUMENT");
    assert(!JSON.stringify(missing.rows).includes("없는 파일"));
});

test("MCP exposes guarded game settings and cannot forward trust or local CLI export", async t => {
    const {id, requests} = await pipe(t);
    const edit = {...guard(state),command:{op:"game_setting",key:"round_seconds",value:45}};
    const script = {...guard(state),command:{op:"game_setting",key:"score_rule",value:"-- 점수\nreturn 42"}};
    const local = {...guard(state),command:{op:"export_game"}};
    const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+rpc(2,"tools/list")
        + tool(3,"studio_state")+tool(4,"studio_action",edit)
        + tool(5,"studio_action",local)+tool(6,"studio_action",{...guard(state),command:{op:"trust_native"}}));
    const schema = rows[1].result.tools.find((item:{name:string}) => item.name === "studio_action").inputSchema;
    assert.match(JSON.stringify(schema),/game_setting/);
    assert.doesNotMatch(JSON.stringify(schema),/export_game|trust_native/);
    assert.deepEqual(rows[3].result.structuredContent,accepted);
    for (const row of rows.slice(4)) assert.equal(row.result.isError,true);
    for (const input of [script,local]) {
        const result = await app("cli.ts",id,["action"],JSON.stringify(input));
        assert.deepEqual(result,{code:0,rows:[{ok:true,result:accepted}]});
    }
    assert.deepEqual(requests,[{op:"state"},{op:"action",...edit},{op:"action",...script},{op:"action",...local}]);
});

test("CLI and MCP accept mesh UUIDs and refuse paths and built-ins before dispatch", async t => {
    const {id,requests} = await pipe(t);
    const entity = randomUUID();
    const input = (value:string) => ({...guard(state),command:{op:"scene",entity,field:"asset_id",value}});
    const valid = input(randomUUID());
    const invalid = [input("builtin.cube"),input("assets/mesh.glb"),input("C:\\mesh.glb")];
    const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_state")
        + tool(3,"studio_action",valid)+invalid.map((args,i)=>tool(i+4,"studio_action",args)).join(""));
    assert.deepEqual(rows[2].result.structuredContent,accepted);
    for (const row of rows.slice(3)) assert.equal(row.result.isError,true);
    for (const args of [valid,...invalid]) {
        const reply = await app("cli.ts",id,["action"],JSON.stringify(args));
        assert.equal(reply.code,args === valid ? 0 : 1);
    }
    assert.deepEqual(requests,[{op:"state"},{op:"action",...valid},{op:"action",...valid}]);
});

test("CLI sends guarded quick save and load without accepting slot paths", async t => {
    const { id, requests } = await pipe(t);
    const commands = [{ op: "quick_save" }, { op: "quick_load" }];
    for (const command of commands) {
        const input = { ...guard(state), command };
        const result = await app("cli.ts", id, ["action"], JSON.stringify(input));
        assert.deepEqual(result, { code: 0, rows: [{ ok: true, result: accepted }] });
        const invalid = { ...input, command: { ...command, path: "file" } };
        const rejected = await app("cli.ts", id, ["action"], JSON.stringify(invalid));
        assert.equal(rejected.rows[0].error.code, "E_ARGUMENT");
    }
    assert.deepEqual(requests, commands.map(command => ({ op: "action", ...guard(state), command })));
});

test("asset library read-only filters and guarded queue submission cross the native protocol", async t => {
    const {id, requests} = await pipe(t);
    const filter = {category:"prop", favorites:true, search:"상자", offset:0, limit:5};
    const enqueue = {op:"asset_studio", action:"enqueue", start:false,
        items:[{category:"prop",prompt:"작은 상자",count:3,style_id:"toon"}]};
    const {rows} = await app("mcp.ts", id, [], init("2025-11-25")
        + tool(2,"studio_asset_library",filter)
        + tool(3,"studio_asset_library",{...filter,limit:10000})
        + tool(4,"studio_action",{...guard(state),command:enqueue}));
    assert.deepEqual(rows[1].result.structuredContent,library);
    assert.equal(rows[2].result.isError,true);
    assert.deepEqual(requests,[{op:"asset_library",...filter},{op:"state"},{op:"action",...guard(state),command:enqueue}]);
});

test("MCP state supplies authorized context and stops an edit if the game notes change", async t => {
    let reads = 0;
    const game = { ...state, project_id:randomUUID(), wiki:{share:true} };
    const { id, requests } = await pipe(t,(socket,request) => {
        const result = request.op === "state" ? game : {
            project:game.project_id, revision:game.revision, notes:[{id:"기획서/검술"}], digest:String(++reads).repeat(64),
        };
        socket.end(JSON.stringify({ok:true,result})+"\n");
    });
    const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_state")+tool(3,"studio_action",action));
    assert.match(rows[0].result.instructions,/wiki_context/);
    assert.equal(rows[1].result.structuredContent.wiki_context.notes[0].id,"기획서/검술");
    assert.equal(rows[2].result.isError,true);
    assert.match(rows[2].result.content[0].text,/E_WIKI_STALE/);
    assert.deepEqual(requests.map(r => r.op),["state","wiki","wiki"]);
});

test("MCP rejects blind edits and failed context reads on a connected shared game", async t => {
    const game = { ...state, project_id:randomUUID(), wiki:{share:true} };
    const { id, requests } = await pipe(t,(socket,request) => {
        const reply = request.op === "state" ? {ok:true,result:game} :
            {ok:false,error:{code:"E_WIKI_BUSY",message:"Try later"}};
        socket.end(JSON.stringify(reply)+"\n");
    });
    const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_action",action)
        +tool(3,"studio_state")+tool(4,"studio_action",action));
    assert.equal(rows[2].result.structuredContent.wiki.context_error,"E_WIKI_BUSY");
    for (const row of [rows[1],rows[3]]) assert.match(row.result.content[0].text,/E_WIKI_STALE/);
    assert.deepEqual(requests.map(r => r.op),["state","state","wiki"]);
});

test("MCP stdio handshake, discovery, state, catalogue, PNG and guarded action interoperate", async t => {
    const { id, requests } = await pipe(t);
    const { code, rows } = await app("mcp.ts", id, [], init("2025-11-25") + rpc(2, "tools/list")
        + tool(3, "studio_state") + tool(4, "studio_commands") + tool(5, "studio_screenshot")
        + tool(6, "studio_action", action) + tool(7, "studio_action", { ...action, expected_context: "old" }));
    assert.equal(code, 0);
    assert.deepEqual(rows.map(row => row.id), [1, 2, 3, 4, 5, 6, 7]);
    assert.equal(rows[0].result.protocolVersion, "2025-11-25");
    assert.deepEqual(rows[1].result.tools.map((tool: { name: string }) => tool.name),
        ["studio_state", "studio_commands", "studio_screenshot", "studio_action", "studio_asset_library",
            "studio_compose", "studio_job", "wiki_search", "wiki_read", "wiki_graph", "wiki_update", "wiki_link",
            "wiki_history", "wiki_audit"]);
    assert.equal(rows[1].result.tools[3].annotations.destructiveHint, true);
    assert.deepEqual(rows[2].result.structuredContent, state);
    assert.deepEqual(JSON.parse(rows[3].result.content[0].text), commands);
    assert.deepEqual(rows[4].result.content, [{ type: "image", ...screenshot }]);
    assert.deepEqual(rows[5].result.structuredContent, accepted);
    assert.equal(rows[6].result.isError, true);
    assert.deepEqual(JSON.parse(rows[6].result.content[0].text), stale);
    assert.deepEqual(requests.map(request => request.op), ["state", "commands", "screenshot", "action", "state", "action"]);
});

test("MCP malformed, cancelled, blind and unsupported requests never reach the editor", async t => {
    const { id, requests } = await pipe(t);
    const { rows } = await app("mcp.ts", id, [], "not json\n" + "x".repeat(132 * 1024) + "\n"
        + tool(0, "studio_action", action) + init("2025-03-26") + rpc(2, "ping")
        + tool(3, "studio_ask") + tool(4, "studio_action", { command: action.command })
        + tool(5, "studio_screenshot", { path: "outside" }) + rpc(6, "nonexistent")
        + tool(7, "studio_state") + tool(8, "studio_action", action)
        + rpc(undefined, "notifications/cancelled", { requestId: 8 }));
    const byId = new Map(rows.map(row => [row.id, row]));
    assert.equal(rows.filter(row => row.error?.code === -32700).length, 2);
    assert.equal(byId.get(0).error.code, -32002);
    assert.equal(byId.get(1).result.protocolVersion, "2025-03-26");
    assert.deepEqual(byId.get(2).result, {});
    assert.equal(byId.get(3).error.code, -32602);
    assert.equal(byId.get(4).result.isError, true);
    assert.equal(byId.get(5).result.isError, true);
    assert.equal(byId.get(6).error.code, -32601);
    assert(!("structuredContent" in byId.get(7).result));
    assert(!byId.has(8));
    assert.deepEqual(requests, [{ op: "state" }]);
});
