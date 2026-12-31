// Opt-in. Only copied data and assets are opened, with no game build, trust grant or model call.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { appendFileSync, cpSync, existsSync, lstatSync, mkdirSync, mkdtempSync, readFileSync,
    realpathSync, truncateSync } from "node:fs";
import { join, resolve, sep } from "node:path";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { app, init, tool } from "./test_client.ts";
import { checkedProposal, guard } from "./commands.ts";
import { modelContext } from "./context.ts";
import { nativeGame } from "./game.ts";

type Field = NonNullable<ReturnType<typeof nativeGame>>["fields"][number];

function sample(field:Field, current:unknown) {
    if ("read_only" in field) return current === "return 3" ? "return 4" : "return 3";
    if (field.type === "color") return current === 0x32d4ab ? "#000000" : "#32D4AB";
    if (field.type === "boolean") return !current;
    if (field.type === "choice") {
        assert(field.options && typeof current === "number");
        return (current+1) % field.options.length;
    }
    assert(field.min !== undefined && field.max !== undefined);
    const preferred = field.type === "integer" ? 45 : 6;
    if (field.min <= preferred && preferred <= field.max && preferred !== current) return preferred;
    return current === field.min ? field.max : field.min;
}

test("a native game accepts typed CLI and MCP drafts, rejects invalid edits and restores the original scene", {
    timeout:120_000,
}, async t => {
    const root = fileURLToPath(new URL("../../",import.meta.url));
    const bin = resolve(process.env.MAHA_BIN ?? join(root,"out/build/windows-build-test/Release"));
    const executable = join(bin,"MachStudio.exe");
    assert(existsSync(executable),"Set MAHA_BIN to the directory containing MachStudio.exe");
    const source = process.env.MAHA_NATIVE_PROJECT;
    assert(source, "Set MAHA_NATIVE_PROJECT to a native project with a numeric field and a bound mesh");
    mkdirSync(join(root,"out"),{recursive:true});
    const workspace = mkdtempSync(join(root,"out","agent-game-"));
    const project = join(workspace,"Game");
    t.diagnostic("Workspace " + workspace);
    for (const item of ["engine.maha.json","modules.lock.json","project.maha.json","primitive.scene.json","assets",".maha/assets"]) {
        if (!existsSync(join(source,item))) continue;
        cpSync(join(source,item),join(project,item),{recursive:true,filter:path=>!lstatSync(path).isSymbolicLink()});
    }
    const saved = () => ["project.maha.json","primitive.scene.json"].map(file => readFileSync(join(project,file)));
    const original = saved();
    const id = randomUUID();
    const studio = spawn(executable,["--hidden","--gpu-debug","--pipe",id,
        "--project",project,"--workspace",workspace],{
        cwd:root,windowsHide:true,stdio:["pipe","inherit","inherit"],
        env:{...process.env,MAHA_WIKI_HOME:join(workspace,"wiki")},
    });
    const closed = once(studio,"exit");
    t.after(async () => {
        if (studio.exitCode === null) studio.stdin.end("q");
        if (!await Promise.race([closed,delay(10_000,false,{ref:false})])) {
            studio.kill();
            await closed;
        }
        assert.deepEqual(saved(),original);
        assert.equal(studio.exitCode,0);
    });
    const cli = async (op:string,input?:object,error?:string) => {
        const {rows:[row]} = await app("cli.ts",id,[op],JSON.stringify(input));
        if (error) assert.equal(row.error?.code,error);
        else assert(row.ok,JSON.stringify(row.error));
        return row.result;
    };
    const action = async (command:object) => {
        const state = await cli("state");
        const result = await cli("action",{...guard(state),command:checkedProposal({command},state)});
        assert.equal(result.status,"succeeded");
        return cli("state");
    };
    const deadline = Date.now()+40_000;
    let start;
    do {
        await delay(250);
        assert.equal(studio.exitCode,null);
        const {rows:[row]} = await app("cli.ts",id,["state"]);
        start = row.result;
        if (start?.project_id && !start.busy && start.renderer.submitted_frames > 5) break;
    } while (Date.now()<deadline);
    assert(start?.project_id && !start.busy,"MachStudio did not open the copied game");
    const game = nativeGame(start);
    assert(game && !game.trusted && !start.dirty && start.mode === "stopped");
    const context = modelContext(start);
    assert.deepEqual(context.native_game,game);
    assert(!("gameplay" in context || "script" in context || "creation" in context));
    const catalogue = await cli("commands");
    assert(catalogue.commands.some((entry:{op:string}) => entry.op === "game_setting"));
    const {rows:[,capture]} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_screenshot"));
    const png = Buffer.from(capture.result.content[0].data,"base64");
    assert.equal(png.subarray(0,8).toString("hex"),"89504e470d0a1a0a");
    assert(png.readUInt32BE(16)>0 && png.readUInt32BE(20)>0);
    const values = (snapshot:typeof start) => snapshot.settings.project_sections["studio.game"].data.values;
    const numeric = game.fields.find(f => f.type === "integer" || f.type === "number");
    assert(numeric && "value" in numeric);
    const command = {op:"game_setting",key:numeric.key,value:sample(numeric,numeric.value)};
    const changed = await action(command);
    assert.equal(values(changed)[numeric.key],command.value);
    assert(changed.dirty && changed.revision === start.revision);
    await cli("action",{...guard(start),command},"E_STALE_CONTEXT");
    await cli("action",{...guard(changed),command:{...command,value:true}},"E_GAME_DATA");
    await cli("action",{...guard(changed),command:{...command,key:"Unknown_Field_" + id.replaceAll("-","")}},"E_GAME_DATA");
    assert.deepEqual(values(await cli("state")),values(changed));
    assert.deepEqual(values(await action({op:"undo"})),values(start));
    assert.deepEqual(values(await action({op:"redo"})),values(changed));
    await action({op:"undo"});

    // Exercise each available kind once, including explicit, unexecuted source through MCP.
    for (const type of ["number","integer","choice","color","boolean","luau"]) {
        const field: Field | undefined = game.fields.find(f => f.type === type);
        if (!field || field === numeric) continue;
        const key: string = field.key;
        const current = values(start)[key];
        const value = sample(field,current);
        if (value === current) continue;
        const state = await cli("state");
        const edit = {op:"game_setting",key,value};
        const checked: Record<string,unknown> = type === "luau" ? edit : checkedProposal({command:edit},state);
        const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_state")
            + tool(3,"studio_action",{...guard(state),command:checked}));
        assert.equal(rows[2].result.structuredContent?.status,"succeeded",rows[2].result.content[0].text);
        assert.equal(values(await cli("state"))[key],checked.value);
        assert.deepEqual(values(await action({op:"undo"})),values(start));
        t.diagnostic("Reverted MCP " + type + " " + key + (type === "luau" ? "" : " = " + value));
    }

    const binding = Object.values(game.roles).find(role => role.required);
    assert(binding);
    const entity = binding.entity;
    const mesh = (snapshot:typeof start) => snapshot.scene.entities.find((e:{id:string}) => e.id === entity).components;
    const selected = await action({op:"select",entity});
    const originalMesh = mesh(selected).mesh_renderer;
    const replacement = selected.assets.find((a:{asset_id:string,stale:boolean}) =>
        a.stale === false && a.asset_id !== originalMesh.asset_id);
    if (replacement) {
        const swap = {op:"scene",entity,field:"asset_id",value:replacement.asset_id};
        for (const value of ["builtin.cube",replacement.source])
            await cli("action",{...guard(selected),command:{...swap,value}},"E_ARGUMENT");
        await cli("action",{...guard(selected),command:{...swap,value:randomUUID()}},"E_ASSET_STALE");
        const swapped = await action(swap);
        assert.deepEqual(mesh(swapped).mesh_renderer,{...originalMesh,asset_id:replacement.asset_id});
        const restored = await action({op:"undo"});
        assert.deepEqual(mesh(restored),mesh(selected));

        // The file can change after the client observed a ready asset. The editor must recheck the project.
        const copy = realpathSync(resolve(project,replacement.source));
        assert(copy.startsWith(realpathSync(join(project,"assets"))+sep));
        const size = lstatSync(copy).size;
        try {
            appendFileSync(copy,"\n");
            const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_state")
                + tool(3,"studio_action",{...guard(restored),command:swap}));
            assert.equal(JSON.parse(rows[2].result.content[0].text).code,"E_ASSET_STALE");
        } finally {
            truncateSync(copy,size);
        }
        const unchanged = await cli("state");
        assert.deepEqual(mesh(unchanged),mesh(selected));
        assert(!unchanged.dirty);
        const {rows} = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,"studio_state")
            + tool(3,"studio_action",{...guard(unchanged),command:swap}));
        assert.equal(rows[2].result.structuredContent?.status,"succeeded");
        assert.deepEqual(mesh(await cli("state")),mesh(swapped));
        assert.deepEqual(mesh(await action({op:"undo"})),mesh(selected));
        t.diagnostic("Reverted CLI and MCP model swaps and rejected stale, missing, path and built-in values");
    }
    const originalPosition = mesh(start).transform.translation;
    const position = [...originalPosition];
    position[0] += .25;
    const moved = await action({op:"scene",entity,field:"translation",value:position});
    assert.deepEqual(mesh(moved).transform.translation,position);
    const final = await action({op:"undo"});
    assert.deepEqual(mesh(final),mesh(start));
    assert(!final.dirty && !final.native_game.trusted && !final.renderer.software && final.renderer.debug_layer);
    assert.equal(final.renderer.errors,0);
    assert.equal(final.revision,start.revision);
    t.diagnostic(JSON.stringify({fields:game.fields.length,roles:Object.keys(game.roles).length,
        cli:command,renderer:final.renderer}));
});
