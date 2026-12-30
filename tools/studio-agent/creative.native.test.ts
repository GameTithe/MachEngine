// Opt-in. This drives a private, hidden DX12 editor and real offline providers, with no Codex invocation.
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { guard } from "./commands.ts";
import { app, init, tool } from "./test_client.ts";

const root = fileURLToPath(new URL("../../", import.meta.url));
const bin = resolve(process.env.MAHA_BIN ?? join(root,"out/build/windows-build-test/Release"));
const load = (file: string) => JSON.parse(readFileSync(file, "utf8"));
const color = { primary:"#22DCCC", secondary:"#F6BD58", accent:"#111F43" };
const model = { method:"blender", category:"weapon", shape:"sword", size:1.1, prompt:"Winged jade sword",
    detail:"ornate", seed:42, ...color };
const slash = { trigger:"slash", style:"slash", seed:213, prompt:null, duration:.5, density:1, intensity:1,
    scale:1, loop:false, arc:158, tilt:24, offset:null, color:color.primary, accent:"#D0FFFF" };
const hit = { ...slash, trigger:"hit", style:"burst", arc:null, tilt:null, color:color.secondary };
const prop = { name:"Chest", translation:[-2,-1.6,0], replace:null,
    model:{ ...model, category:"prop", shape:"chest", size:.84, prompt:"A matching chest" } };

function replay(project: string, output: string, ticks: number, turn = false) {
    const build = load(join(project,".maha/build.json"));
    const dir = dirname(build.build_lock);
    const session = readdirSync(dir).find(f => /^session-.*\.json$/.test(f));
    assert(session);
    const request = load(join(dir, session));
    const events = [{tick:16,key:"W",down:true},{tick:48,key:"W",down:false}];
    const tape = [...events, ...[51,82,114].flatMap(tick => [true,false].map((down,i) =>
        ({tick:tick+i,key:"LEFT",down,viewport_uv:[.5,.5]})))];
    const id = ticks + (turn ? "-turn" : "");
    const file = join(output,"replay-" + id + ".json");
    const capture = join(output, "frame-" + id + ".bmp");
    const actions = turn ? [...tape.slice(0,4),{tick:53,key:"DX",delta:200}] : tape;
    writeFileSync(file, JSON.stringify({ ...request, character_replay:actions, ticks, capture, gpu_debug:true }));
    const r = JSON.parse(execFileSync(build.artifact,[join(dir,"selected.lock.json"), file],{
        windowsHide:true, cwd:project, encoding:"utf8", timeout:120000, maxBuffer:8 * 1024 * 1024,
    }));
    writeFileSync(join(output,"evidence-" + id + ".json"), JSON.stringify(r));
    assert.equal(r.gpu.errors,0);
    assert.equal(r.gpu.software_adapter,false);
    assert.equal(r.gpu.submitted_frames,ticks);
    assert.equal(r.vfx.dropped,0);
    assert.equal(r.vfx.truncated_frames,0);
    assert.ok(existsSync(capture));
    return r;
}

test("MCP makes a playable scene, replays input, rejects stale or unsafe work and restores a revision", {
    timeout: 1_500_000,
}, async t => {
    mkdirSync(join(root,"out"),{recursive:true});
    const workspace = mkdtempSync(join(root,"out","creative-e2e-"));
    const project = join(workspace,"Jade");
    const data = join(project,"project.maha.json");
    t.diagnostic("Evidence " + workspace);
    execFileSync(join(bin,"maha.exe"),["project","create",project,"--preset","action.third_person.toon"],
        {windowsHide:true,cwd:root});
    const id = randomUUID();
    const studio = spawn(join(bin,"MachStudio.exe"),["--hidden","--gpu-debug","--pipe",id,
        "--project",project,"--workspace",workspace],{cwd:root,windowsHide:true,stdio:["pipe","inherit","inherit"]});
    const closed = once(studio,"exit");
    t.after(async ()=>{
        if(studio.exitCode === null) studio.stdin.write("q");
        if(!await Promise.race([closed,delay(15000,false,{ref:false})])) studio.kill();
    });
    const call = async (name:string,args = {},expectedError?:string) => {
        const response = await app("mcp.ts",id,[],init("2025-11-25")+tool(2,name,args));
        assert.equal(response.code,0);
        const result = response.rows[1].result;
        if(expectedError) {
            assert.equal(result.isError,true);
            assert.equal(JSON.parse(result.content[0].text).code,expectedError);
        } else assert(!result.isError,result.content[0].text.slice(0,320));
        return result.structuredContent;
    };
    const state = () => call("studio_state");
    const action = async(command:object) => call("studio_action",{...guard(await state()), command});
    const wait = async (id:string, status="succeeded") => {
        const end = Date.now()+500_000;
        while(Date.now()<end){
            const j = await call("studio_job",{id});
            if(!["running","cancelling"].includes(j.status)){
                assert.equal(j.status,status,JSON.stringify(j).slice(0,750));
                return j;
            }
            await delay(750);
        }
        assert.fail("Production timed out");
    };
    let start;
    for(let i=0;i<140;i++){
        try {
            const current = await state();
            if(current.project_id && !current.busy){start=current;break;}
        } catch(e) {if(studio.exitCode!==null) throw e;}
        await delay(200);
    }
    assert(start?.project_id);
    const before = readFileSync(data);
    const hero = start.scene.entities.find((e:{id:string,components:{character_motor?:object}}) =>
        e.components.character_motor && e.id !== start.settings.arena.enemy);
    const entity = hero.id;
    const command = {op:"compose",request_id:randomUUID(),entity,expected_sha256:start.gameplay.sha256,allow_art:false,
        avatar:{method:"atlas",...color},weapon:model,props:[prop],motion:null,effects:[slash,hit],
        source:start.gameplay.source.replace("slash = false","slash = frame.attack_pressed")};
    assert.notEqual(command.source,start.gameplay.source);
    const compose = async (changes:object) => call("studio_compose",{...guard(await state()),
        command:{...command,request_id:randomUUID(),...changes}});
    await call("studio_compose",{...guard(start),command:{...command,allow_art:true}},"E_PERMISSION");
    await call("studio_compose",{...guard(start),expected_context:"stale",command},"E_STALE_CONTEXT");
    const unmatched = await compose({source:null});
    assert.equal((await wait(unmatched.job,"failed")).code,"E_CREATION");
    const cancel = await compose({});
    await action({op:"cancel_job",id:cancel.job});
    await wait(cancel.job,"cancelled");
    assert.deepEqual(readFileSync(data),before);
    const args = {...guard(await state()),command};
    const accepted = await call("studio_compose",args);
    assert.equal(accepted.job,command.request_id);
    assert.equal((await call("studio_compose",args)).replayed,true);
    await call("studio_compose",{...args,command:{...command,weapon:null}},"E_REQUEST_CONFLICT");
    const result = await wait(accepted.job);
    assert.equal(result.verification.submitted_frames,180);
    assert.equal(result.verification.errors,0);
    assert.equal(result.production.steps.length,5);
    const after = await state();
    assert.equal(after.revision,start.revision+1);
    assert.equal(after.gameplay.source,command.source);
    assert.equal(after.scene.entities.length,start.scene.entities.length+2);
    for (const [name,asset] of [["Atlas 로봇",result.production.avatar],["검",result.production.weapon],
        [prop.name,result.production.props[0].asset_id]]) {
        assert(after.registered_models.some((m:{name:string,registered:string[]}) =>
            m.name === name && m.registered.includes(asset)),name);
    }
    const live = load(data);
    assert.equal(live.settings.combat.animation.motion_set.hand_joint,9);
    assert.equal(live.settings.combat.effects.length,2);
    const first = replay(project,workspace,57);
    const combat = first.arena.current.combat;
    assert.equal(combat.visual_pose.clip,"attack");
    assert.equal(first.arena.current.enemy_health,20);
    assert.equal(first.vfx.started.mach_player_slash,1);
    assert.equal(first.vfx.started.mach_player_hit,1);
    const blade = (frame:typeof first) => frame.render_snapshot.mesh_draws.find((draw:{entity:string}) =>
        draw.entity === live.settings.character_presentation.loadout.weapon).world;
    // At contact the blade's local +Z must point down the attack ray even after rotating the camera.
    assert.ok(blade(first)[2][0] > .99);
    const turned = replay(project,workspace,57,true);
    assert.ok(Math.abs(turned.camera.yaw_rad - first.camera.yaw_rad) > .5);
    assert.equal(turned.arena.current.enemy_health,20);
    assert.deepEqual(blade(turned),blade(first));
    const end = replay(project,workspace,151);
    assert.equal(end.arena.current.enemy_health,0);
    assert.equal(end.arena.current.combat.visual_pose.clip,"idle");
    assert.equal(end.vfx.started.mach_player_slash,3);
    assert.equal(end.vfx.started.mach_player_hit,3);
    // The mesh picker must not lose the generated rig or leave a new grip on the old actor.
    const equip = (model:string) => action({op:"scene",field:"loadout",entity,value:{model,weapon:null}});
    const held = (s:typeof after) => s.scene.entities.find((e:{id:string}) =>
        e.id === s.settings.character_presentation.loadout.weapon).components.transform;
    await equip(hero.components.mesh_renderer.asset_id);
    const original = await state();
    assert.equal(original.settings.combat.animation.motion_set,undefined);
    assert.equal(original.creation.recipes.avatar,undefined);
    assert.notDeepEqual(held(original),held(after));
    await equip(live.settings.combat.animation.asset_id);
    const restored = await state();
    assert.deepEqual(restored.settings.combat.animation,after.settings.combat.animation);
    assert.deepEqual(restored.creation.recipes.avatar,after.creation.recipes.avatar);
    assert.deepEqual(held(restored),held(after));
    await action({op:"undo"});
    await action({op:"undo"});
    assert.equal((await state()).dirty,false);
    const broken = await compose({avatar:null,props:[],effects:[],expected_sha256:after.gameplay.sha256,
        source:"--!strict\nreturn {gameplay_update = function(frame: GameplayFrame): GameplayDecision return 4 end}"});
    const failure = await wait(broken.job,"failed");
    assert.match(failure.code,/^E_SCRIPT_/);
    assert.deepEqual(load(data),live);
    // A valid result for the four preflight frames can still fail after a render session has started.
    const lateError = command.source.replace("speed_scale = 1","speed_scale = if frame.tick == 12 then 3 else 1");
    assert.notEqual(lateError,command.source);
    const delayed = await compose({avatar:null,weapon:null,props:[],effects:[{...hit,color:"#FF8800"}],
        expected_sha256:after.gameplay.sha256,source:lateError});
    assert.equal((await wait(delayed.job,"failed")).code,"E_SCRIPT_RUNTIME");
    assert.deepEqual(load(data),live);
    assert.equal((await state()).revision,after.revision);
    await wait((await action({op:"undo"})).job);
    assert.deepEqual(load(data),JSON.parse(before.toString("utf8")));
    await wait((await action({op:"redo"})).job);
    assert.deepEqual(load(data),live);
    t.diagnostic("Player " + result.verification.adapter + " / 3 attacks, 3 impacts, 0 GPU errors");
});
