import assert from "node:assert/strict";
import { spawn, execFileSync } from "node:child_process";
import { once } from "node:events";
import { mkdtempSync, readFileSync, writeFileSync } from "node:fs";
import { randomUUID } from "node:crypto";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { editor } from "../tools/studio-agent/client.ts";
import { guard } from "../tools/studio-agent/commands.ts";

const exe = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const root = mkdtempSync(join(process.cwd(), "studio-native-"));
const workspace = join(root, "테스트 작업공간");
const project = join(workspace, "Arena");
const named = name => join(root, name);
const save = (name, obj) => writeFileSync(named(name + ".json"), JSON.stringify(obj, null, 2));
const inspect = () => JSON.parse(execFileSync(cli, ["project","inspect","--project",project,"--json"],
    { windowsHide: true, encoding: "utf8", maxBuffer: 32 << 20 })).result;
const entity = (s, id) => s.scene.entities.find(e => e.id === id);
const session = randomUUID();
const bridge = editor(session, 20_000);
const state = () => bridge({op:"state"});
execFileSync(cli, ["project", "create", project, "--preset", "action.third_person.toon"], { windowsHide: true });
const child = spawn(exe, ["--hidden", "--workspace", workspace, "--project", project, "--pipe", session,
    ...(process.env.MAHA_STUDIO_DEBUG ? ["--gpu-debug"] : [])],
    { windowsHide:true, stdio:["pipe","inherit","inherit"] });
const closed = once(child, "exit");
const act = (s,command) => bridge({ op:"action",...guard(s),command });
const command = async action => act(await state(),action);
const until = async (predicate, timeout=25_000) => {
    const end = Date.now() + timeout;
    let current;
    while (Date.now() < end) {
        assert.equal(child.exitCode, null, "Studio exited");
        try {
            current = await state();
            if (predicate(current)) return current;
        } catch(e) {
            if (e.code !== "E_STUDIO_UNAVAILABLE" || current) throw e;
        }
        await delay(130);
    }
    throw Error("Studio timed out: " + JSON.stringify({job:current?.job,mode:current?.mode,events:current?.diagnostics}));
};
async function job(action, expected="succeeded") {
    const result = await command(action);
    assert.equal(result.status,"accepted",JSON.stringify(result));
    const s = await until(s => s.job.id === result.job && s.job.status !== "running", 600_000);
    assert.equal(s.job.status,expected,JSON.stringify(s.job));
    return s;
}

async function capture(name) {
    const image = await bridge({op:"screenshot"});
    assert.equal(image.mimeType,"image/png");
    const bytes = Buffer.from(image.data, "base64");
    assert.equal(bytes.subarray(0,8).toString("hex"), "89504e470d0a1a0a");
    assert.ok(bytes.readUInt32BE(16) >= 1024 && bytes.readUInt32BE(20) >= 600);
    writeFileSync(named(name + ".png"),bytes);
    return bytes;
}

async function test() {
    console.log("MachStudio integration evidence",root,"PID",child.pid);
    const start = await until(s => s.panels.scene.visible && s.panels.assets.visible && s.renderer.submitted_frames > 5,60_000);
    save("initial",start);
    assert.equal(start.revision,0);
    assert.ok(start.renderer.skinned_draws > 0 && !start.renderer.software);
    assert.equal(start.renderer.errors,0);
    assert.ok(start.controls.some(c => c.id === "transform.translation.X" && c.enabled));
    assert.ok(start.viewport.items.some(i => i.id === start.selected && i.pick_screen));
    assert.ok((await bridge({op:"commands"})).commands.some(c => c.op === "script"));
    const initial = await capture("edit");
    await act(start,{op:"tool",tool:"rotate"});
    await assert.rejects(act(start,{op:"select",entity:null}),{code:"E_STALE_CONTEXT"});
    const newest = await state();
    await assert.rejects(bridge({op:"action",...guard(newest),expected_revision:1,command:{op:"undo"}}),
        {code:"E_STALE_REVISION"});
    await assert.rejects(act(newest,{op:"scene",field:"delete",entity:start.selected,value:true}),
        {code:"E_ENTITY_REFERENCED"});
    await command({op:"panel",panel:"inspector",visible:false});
    assert.ok(!(await state()).controls.some(c => c.panel === "inspector"));
    await command({op:"panel",panel:"inspector",visible:true});
    await until(s=>s.panels.inspector.visible);
    await command({op:"panel",panel:"scene",visible:false});
    const hidden = await until(s=>!s.panels.scene.visible && !s.viewport.visible);
    const uiOnly = await until(s=>s.renderer.submitted_frames >= hidden.renderer.submitted_frames + 3);
    assert.equal(uiOnly.renderer.skinned_draws,hidden.renderer.skinned_draws);
    await command({op:"panel",panel:"scene",visible:true});
    await until(s=>s.viewport.visible && s.renderer.skinned_draws > uiOnly.renderer.skinned_draws);
    await command({op:"scene",field:"create",value:[0,0,.5]});
    const cube = (await state()).selected;
    assert.notEqual(cube,start.selected);
    await command({op:"scene",field:"name",entity:cube,value:"저장할 상자"});
    await command({op:"scene",field:"translation",entity:cube,value:[1,2,.5]});
    await command({op:"scene",field:"scale",entity:cube,value:[1,1.5,1]});
    await command({op:"scene",field:"parent",entity:cube,value:"73000000-0000-4000-8000-000000000100"});
    const parented = await state();
    assert.deepEqual(parented.viewport.items.find(e=>e.id===cube).position,[1,2,.5]);
    await command({op:"scene",field:"delete",entity:cube,value:true});
    assert.equal(entity(await state(),cube),undefined);
    await command({op:"undo"});
    assert.deepEqual(entity(await state(),cube),entity(parented,cube));
    await command({op:"redo"});
    assert.equal(entity(await state(),cube),undefined);
    await command({op:"undo"});
    await command({op:"scene",field:"parent",entity:cube,value:null});
    await command({op:"prefab",entity:cube,action:"create"});
    const instance = (await command({op:"prefab",entity:cube,action:"instantiate"})).selected;
    assert.notEqual(cube,instance);
    const color = [.9,.2,.1,1];
    await command({op:"scene",field:"color",entity:instance,value:color});
    await command({op:"scene",field:"translation",entity:cube,value:[0,1,.5]});
    await assert.rejects(command({op:"scene",field:"color",entity:cube,value:[0,0,1,1]}),
        {code:"E_PREFAB_CONFLICT"});
    const changes = { camera_distance: 5.5, rotation_speed: 1.35, movement_mode: "arrows", aim_mode: "movement" };
    for (const fields of [{ missing: 1 }, { rotation_speed: 6 }, { camera_distance: 5.5, aim_mode: false },
        { combat_enabled: false, damage: 30 }]) {
        await assert.rejects(command({op:"profile", fields}), {code:"E_ARGUMENT"});
    }
    assert.equal((await state()).parameters.camera_distance.value, 4);
    await command({op:"profile", fields:changes});
    const draft = await state();
    for (const [key, value] of Object.entries(changes)) assert.equal(draft.parameters[key].value, value);
    assert.equal(inspect().settings.module_settings, undefined);
    assert.equal(entity(draft,instance).prefab.role,"instance");
    assert.deepEqual(entity(draft,instance).components.mesh_renderer.color,color);
    assert.equal(draft.revision,0);
    assert.ok(draft.dirty && draft.history.can_undo);
    assert.equal(entity(inspect(),cube),undefined);
    await assert.rejects(command({op:"refresh"}),{code:"E_UNSAVED"});
    const play = await command({op:"play"});
    assert.equal(play.status,"accepted");
    const preparing = await until(s=>s.job.id === play.job &&
        s.controls.some(c=>c.id === "play.preparing"));
    assert.equal(preparing.mode,"stopped");
    assert.equal(preparing.job.status,"running");
    assert.ok(preparing.controls.some(c=>c.id === "play" && !c.enabled));
    await capture("preparing");
    await until(s=>s.mode==="playing" && s.runtime.tick > 2, 600_000);
    await command({op:"stop"});
    const saved = await until(s=>s.mode==="stopped");
    assert.equal(saved.revision,1);
    assert.ok(!saved.dirty && saved.history.can_undo);
    const onDisk = inspect();
    assert.equal(onDisk.revision,1);
    assert.deepEqual(onDisk.settings.module_settings, changes);
    assert.equal(onDisk.build.configuration,"development");
    assert.equal(onDisk.build.cmake_config,"Release");
    assert.equal(onDisk.build.studio_ready,true);
    assert.deepEqual(entity(onDisk,cube).components,entity(draft,cube).components);
    assert.deepEqual(entity(onDisk,instance).components,entity(draft,instance).components);
    assert.equal(entity(onDisk,cube).name,"저장할 상자");
    const asset = saved.assets[0];
    await job({op:"asset_reimport",asset_id:asset.asset_id,expected_key:asset.key});
    await assert.rejects(command({op:"asset_reimport",asset_id:asset.asset_id,expected_key:"0".repeat(64)}),
        {code:"E_ASSET_STALE"});
    const bad = await job({op:"script",expected_sha256:saved.script.sha256,
        source:"--!strict\nreturn { combat_update = function(frame: CombatFrame): CombatDecision return frame.unknown end }"},"failed");
    assert.equal(bad.job.code,"E_SCRIPT_TYPE");
    assert.equal(bad.revision,1);
    assert.equal(bad.script.sha256,saved.script.sha256);
    assert.equal(inspect().build.build_id,onDisk.build.build_id);
    await command({op:"play"});
    const playing = await until(s=>s.mode==="playing" && s.runtime.tick > 2);
    assert.ok(playing.runtime.visible && !playing.viewport.visible);
    const active = await until(s=>s.runtime.gpu.submitted_frames > playing.runtime.gpu.submitted_frames);
    assert.equal(active.renderer.skinned_draws,playing.renderer.skinned_draws);
    await command({op:"pause"});
    const paused = await until(s=>s.mode==="paused");
    const tick = paused.runtime.tick;
    await delay(230);
    assert.equal((await state()).runtime.tick,tick);
    assert.notDeepEqual(initial,await capture("paused"));
    const stable = await state();
    const previews = await Promise.allSettled([bridge({op:"screenshot"}), bridge({op:"screenshot"})]);
    assert.ok(previews.some(p=>p.status==="fulfilled"));
    for (const preview of previews) {
        if (preview.status === "rejected") {
            assert.equal(preview.reason.code,"E_BUSY");
        } else {
            assert.equal(preview.value.revision,stable.revision);
            assert.equal(preview.value.context,stable.context);
            assert.equal(preview.value.mimeType,"image/png");
        }
    }
    const frozen = await state();
    assert.equal(frozen.runtime.tick,tick);
    assert.equal(frozen.runtime.gpu.submitted_frames,paused.runtime.gpu.submitted_frames);
    assert.ok(paused.controls.some(c=>c.id==="quick_save" && c.enabled));
    const checkpoint = await job({op:"quick_save"});
    assert.equal(checkpoint.runtime.save.phase,"saved");
    assert.equal(checkpoint.runtime.save.tick,tick);
    await command({op:"step"});
    await until(s=>s.runtime.tick === tick+1);
    const advanced = await job({op:"quick_load"});
    assert.equal(advanced.runtime.save.phase,"loaded");
    assert.equal(advanced.mode,"paused");
    assert.notEqual(advanced.runtime.pid,paused.runtime.pid);
    assert.equal(advanced.runtime.tick,tick);
    assert.equal(advanced.runtime.player_hp,paused.runtime.player_hp);
    assert.equal(advanced.runtime.combat_enabled,true);
    assert.equal(advanced.runtime.navigation_enabled,true);
    assert.equal(advanced.runtime.active_switches,0);
    save("restored",advanced);
    await assert.rejects(command({op:"scene",entity:cube,field:"delete",value:true}),{code:"E_BUSY"});
    await command({op:"panel",panel:"modules",visible:true});
    const setting = (s, id) => s.controls.find(c=>c.id === "settings."+id);
    const options = await until(s=>s.panels.modules.visible && setting(s,"style.pbr")?.enabled);
    assert.equal(setting(options,"style.toon").value,true);
    assert.equal(setting(options,"camera.third_person").value,true);
    assert.deepEqual(setting(options,"interaction_enabled").command, {op:"profile",fields:{interaction_enabled:true}});
    const style = await job({...setting(options,"style.pbr").command, fields:{
        combat_enabled:false, navigation_enabled:false, interaction_enabled:true
    }});
    assert.equal(style.preset,"action.third_person.pbr");
    assert.equal(style.revision,2);
    assert.equal(style.mode,"paused");
    assert.equal(style.runtime.tick,advanced.runtime.tick);
    assert.equal(style.runtime.player_hp,advanced.runtime.player_hp);
    assert.equal(style.runtime.camera,advanced.runtime.camera);
    assert.equal(style.runtime.damage,advanced.runtime.damage);
    assert.equal(style.runtime.combat_enabled,false);
    assert.equal(style.runtime.navigation_enabled,false);
    assert.ok(style.modules.activation_order.includes("maha.interaction.switch"));
    assert.equal(style.parameters.damage.enabled,false);
    assert.equal(setting(style,"damage").enabled,false);
    assert.ok(setting(style,"damage").disabled_reason);
    const gated = await job({op:"quick_save"});
    assert.equal(gated.runtime.save.tick, tick);
    const back = await job({op:"quick_load"});
    assert.equal(back.runtime.tick,tick);
    assert.equal(back.runtime.combat_enabled,false);
    assert.equal(back.runtime.navigation_enabled,false);
    assert.deepEqual(style.modules.bindings,{...options.modules.bindings,"render.style":"maha.render.pbr"});
    assert.equal(style.runtime.reload.phase,"applied");
    assert.equal(style.runtime.gpu.errors,0);
    save("style",style);
    const switched = await job({...setting(style,"camera.top_down").command,fields:{
        damage:17, movement_speed:7.25, combat_enabled:true, navigation_enabled:true, interaction_enabled:false
    }});
    assert.equal(switched.preset,"action.top_down.pbr");
    assert.equal(switched.modules.bindings["render.style"],style.modules.bindings["render.style"]);
    assert.equal(switched.modules.bindings["control.player"],"maha.control.top_down");
    assert.equal(switched.modules.bindings["aim.player"],"maha.aim.cursor_ground");
    assert.equal(setting(switched,"camera.top_down").value,true);
    assert.equal(setting(switched,"style.pbr").value,true);
    assert.equal(switched.runtime.reload.phase,"applied");
    assert.equal(switched.mode,"paused");
    assert.notEqual(switched.runtime.pid,style.runtime.pid);
    assert.equal(switched.runtime.tick,advanced.runtime.tick);
    assert.equal(switched.runtime.player_hp,advanced.runtime.player_hp);
    assert.equal(switched.runtime.damage,17);
    assert.equal(switched.runtime.combat_enabled,true);
    assert.equal(switched.runtime.navigation_enabled,true);
    assert.equal(switched.modules.activation_order.includes("maha.interaction.switch"),false);
    assert.equal(switched.parameters.movement_speed.value,7.25);
    assert.equal(inspect().settings.movement_speed,7.25);
    assert.equal(switched.revision,3);
    assert.equal(switched.parameters.camera_distance,undefined);
    assert.equal(switched.parameters.rotation_speed.enabled,false);
    assert.ok(switched.parameters.rotation_speed.reason);
    assert.deepEqual(inspect().settings.module_settings,changes);
    await capture("reload");
    save("reload",switched);
    assert.equal((await state()).renderer.skinned_draws,playing.renderer.skinned_draws);
    await command({op:"resume"});
    await until(s=>s.mode==="playing" && s.runtime.tick>tick+3);
    await command({op:"stop"});
    const stopped = await until(s=>s.mode==="stopped");
    assert.ok(stopped.viewport.visible && stopped.renderer.skinned_draws > playing.renderer.skinned_draws);
    assert.deepEqual(stopped.scene,switched.scene);
    assert.equal(stopped.runtime.gpu.errors,0);
    assert.equal(stopped.renderer.errors,0);
    const undone = await job({op:"undo"});
    assert.equal(undone.preset,style.preset);
    assert.equal(undone.parameters.movement_speed.value,start.parameters.movement_speed.value);
    assert.equal(undone.revision,4);
    assert.equal(undone.parameters.camera_distance.value,5.5);
    assert.equal(undone.parameters.rotation_speed.value,1.35);
    assert.equal(undone.parameters.rotation_speed.enabled,true);
    assert.equal(undone.parameters.combat_enabled.value,false);
    assert.equal(undone.parameters.damage.enabled,false);
    assert.equal(undone.parameters.interaction_enabled.value,true);
    const redone = await job({op:"redo"});
    assert.equal(redone.preset,"action.top_down.pbr");
    assert.equal(redone.parameters.movement_speed.value,7.25);
    assert.equal(redone.revision,5);
    assert.equal(redone.parameters.camera_distance,undefined);
    assert.deepEqual(inspect().settings.module_settings, changes);
    assert.equal(redone.history.can_redo,false);
    assert.equal(redone.renderer.errors,0);
    assert.equal(inspect().revision,5);
    const finalBuild = JSON.parse(readFileSync(join(project,".maha","build.json")));
    assert.equal(finalBuild.revision,5);
    assert.equal(finalBuild.configuration,"development");
    assert.equal(finalBuild.static_crt,false);
    assert.equal(finalBuild.cmake_config,"Release");
    save("final", redone);
    // Reuse the registered fixture as a held mesh. Invalid logic must not publish either edit.
    const player = redone.scene.entities.find(e => e.name === "Player").id;
    const loadout = {entity:player, model:null, weapon:asset.asset_id};
    const request = {op:"gameplay", expected_sha256:redone.gameplay.sha256, loadout};
    const source = redone.gameplay.source.replace("slash = false","slash = frame.attack_pressed");
    const invalid = await job({...request,source:source.replace("speed_scale = 1","speed_scale = 3")},"failed");
    assert.equal(invalid.revision,5);
    assert.equal(invalid.settings.character_presentation.loadout,undefined);
    assert.equal(invalid.gameplay.sha256,redone.gameplay.sha256);
    assert.equal(inspect().build.build_id,finalBuild.build_id);
    const applied = await job({...request,source});
    assert.equal(applied.gameplay.source,source);
    assert.equal(applied.script_tab,"gameplay");
    const held = applied.settings.character_presentation.loadout.weapon;
    assert.equal(entity(applied,held).parent,player);
    assert.equal(entity(applied,held).components.mesh_renderer.asset_id,asset.asset_id);
    const stale = await job({...request,source:null,loadout:null},"failed");
    assert.equal(stale.job.code,"E_STALE_SCRIPT");
    const restored = await job({op:"undo"});
    assert.equal(restored.gameplay.sha256,redone.gameplay.sha256);
    assert.equal(entity(restored,held),undefined);
    const equipOnly = await job({...request,source:restored.gameplay.source});
    assert.equal(equipOnly.gameplay.origin,"module");
    assert.equal(equipOnly.gameplay.sha256,restored.gameplay.sha256);
    assert.equal(entity(equipOnly,equipOnly.settings.character_presentation.loadout.weapon).parent,player);
    const noop = await job({...request,source:restored.gameplay.source},"failed");
    assert.equal(noop.job.code,"E_UNCHANGED");
    assert.equal(noop.revision,equipOnly.revision);
    save("gameplay",applied);
    child.stdin.write("q");
    const [status] = await Promise.race([closed,delay(10_000,[null],{ref:false})]);
    assert.equal(status,0,"Studio shutdown or GPU validation failure");
    console.log("MachStudio passed",redone.renderer.adapter,redone.revision,"revisions");
}

try {
    await test();
} finally {
    if (child.exitCode === null) child.kill();
}
