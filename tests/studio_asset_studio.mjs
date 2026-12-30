// No network requests or real user projects. Launch the native panel, queue worker and DX12 preview.
import assert from "node:assert/strict";
import {execFileSync} from "node:child_process";
import {copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, writeFileSync} from "node:fs";
import {dirname,join,resolve} from "node:path";
import {fileURLToPath} from "node:url";
import {runStudio} from "./studio_session.mjs";
import {guard} from "../tools/studio-agent/commands.ts";

const studio = resolve(process.argv[2]), cli = resolve(process.argv[3]);
const python = process.argv[4] || process.env.MAHA_CHARACTER_PYTHON || join(process.env.USERPROFILE,"MachAI/.venv/Scripts/python.exe");
const worker = fileURLToPath(new URL("../tools/character/asset_worker.py",import.meta.url));
const workspace = mkdtempSync(join(process.cwd(), "studio-lib-"));
const project = join(workspace, "섬 마을");
const fixture = fileURLToPath(new URL("./fixtures/assets/material.png",import.meta.url));
const invoke = (...args) => JSON.parse(execFileSync(cli, [...args, "--json"], {
    windowsHide:true, encoding:"utf8", timeout:120000, maxBuffer:32<<20,
})).result;
invoke("project","create",project,"--preset","action.third_person.toon");
copyFileSync(fixture,join(project,"입력.png"));
const manifest = readFileSync(join(project,"project.maha.json"));

async function test(api) {
    const {bridge,state,until} = api;
    // A dock focus change can invalidate a guard after the read. A rejected
    // context is pre-dispatch. Never retry timeouts or accepted work.
    const act = async command => {
        for (let i=0;;i++) {
            try { return await api.act(command); }
            catch (error) {
                if (error.code !== "E_STALE_CONTEXT" || i>=3) throw error;
            }
        }
    };
    const client = s => s.asset_studio.library;
    const read = (fields = {}) => bridge({op:"asset_library",...fields});
    const asset = async (action, fields = {}) => {
        const response = await act({op:"asset_studio",action,...fields});
        if (!response.asset_request) return response;
        const final = await until(s=>client(s).request.id === response.asset_request
            && !client(s).pending && (client(s).request.status === "failed"
            || client(s).revision >= client(s).request.result.revision));
        assert.notEqual(client(final).request.status,"failed",JSON.stringify(client(final)));
        return client(final).request.result;
    };
    const navigate = fields=>asset("navigate",fields);
    await navigate({tab:"library",expanded:true});
    const opened = await until(s=>s.panels.character.visible && !client(s).pending &&
        (client(s).revision > 0 || client(s).error));
    assert.equal(client(opened).error,"");
    const db = await read();
    assert.equal(db.styles.length,8);
    assert.equal(db.categories.length,6);
    assert(db.assets.length);
    const first = db.assets.find(a=>a.versions.some(v=>v.asset_id && v.model.endsWith(".gltf")));
    assert(first);
    const version = first.versions[0];
    assert(existsSync(join(project,version.thumbnail)));
    await navigate({asset:first.id,version:version.id,detail:"model"});
    const loaded = await until(s=>s.asset_studio.preview.loaded || s.asset_studio.preview.error);
    assert.equal(loaded.renderer.software, process.env.MAHA_TEST_WARP === "1");
    assert.equal(loaded.asset_studio.preview.error,"");
    assert.equal(loaded.asset_studio.preview.triangles,version.triangles);
    assert(loaded.controls.some(c=>c.id.startsWith("asset_studio.")));
    await asset("preview",{options:{mode:"wireframe",style:"toon",view:"left",zoom:1.15,fullscreen:true}});
    await until(s=>s.asset_studio.preview.fullscreen && s.asset_studio.preview.mode === "wireframe");
    await asset("preview",{options:{fullscreen:false,view:"reset",mode:"lit"}});
    await until(s=>!s.asset_studio.preview.fullscreen);
    await asset("edit",{asset:first.id,folder:"캐릭터/테스트",name:"모험가",tags:["주인공"],favorite:true});
    assert.equal((await read({favorites:true,search:"주인공",category:"character"})).assets[0].name,"모험가");
    assert.equal((await read({folder:"캐릭터"})).assets[0].id,first.id);
    assert.equal((await read({folder:"캐릭"})).assets.length,0);
    const custom = await asset("save_style",{style:{id:"toon",name:"사과 마을",images:["입력.png"]},
        duplicate:true,activate:true});
    assert.equal((await read()).active_style,custom.style_id);
    await navigate({tab:"generate"});
    const input = {name:"비상 상자",prompt:"나무 상자 하나",image:"입력.png",category:"prop",count:2};
    const reply = await asset("enqueue",{items:[input,{category:"weapon",prompt:"검 한 자루",count:1}],start:false});
    assert.equal(reply.jobs.length,3);
    await navigate({tab:"queue"});
    const queue = (await read()).queue;
    assert.equal(queue.length,3);
    assert(queue.every(j=>j.status==="pending" && j.style.id===custom.style_id));
    assert.equal(queue[0].group,queue[1].group);
    assert.notEqual(queue[1].group,queue[2].group);
    assert(queue[0].image.startsWith(".maha/studio/refs/"));
    assert.equal((await read({job:queue[2].id})).queue.length,1);
    await asset("select_style",{style_id:"pbr"});
    assert.equal((await read()).queue[0].style.id,custom.style_id);
    for (const job of queue) await asset("remove",{job:job.id});
    assert.equal((await read()).assets.length,db.assets.length);
    await navigate({tab:"styles"});
    const screenshot=await bridge({op:"screenshot"});
    writeFileSync(join(workspace,"styles.png"),Buffer.from(screenshot.data,"base64"));
    const rejected = await act({op:"asset_studio",action:"enqueue",items:[{category:"prop",image:fixture}]});
    const failed = await until(s=>client(s).request.id===rejected.asset_request && client(s).request.status==="failed");
    assert(client(failed).error);
    assert.equal((await read()).queue.length,0);
    await asset("sync");
    await navigate({tab:"library",expanded:false});
    await until(s=>!s.busy && !client(s).pending);
    // A second worker can edit a label while an unrelated scene action is in flight.
    // Use the original guards once, without retries, across a real library refresh.
    const prior = await state(), revision = client(prior).revision;
    const external = JSON.parse(execFileSync(python,["-E","-s","-X","utf8",worker,"--project",project,
        "--assetcook",join(dirname(studio),"assetcook.exe")],{windowsHide:true,encoding:"utf8",timeout:30000,
        input:JSON.stringify({action:"edit",asset:first.id,name:"변경된 모험가",revision})}));
    assert(external.ok && external.result.revision>revision);
    const next = await until(s=>client(s).revision===external.result.revision && !client(s).pending);
    assert.equal(next.context,prior.context,"Metadata refresh invalidated scene guards");
    const guarded = command=>bridge({op:"action",...guard(prior),command});
    for (const command of [{action:"edit",asset:first.id,name:"오래된 입력"},{action:"navigate",asset:first.id}]) {
        await assert.rejects(guarded({op:"asset_studio",...command,revision}),{code:"E_STALE_CONTEXT"});
    }
    assert.equal((await read({asset:first.id})).assets[0].name,"변경된 모험가");
    const before = prior.scene.entities.length;
    await guarded({op:"scene",field:"create_asset",value:{asset_id:version.asset_id,translation:[1,0,0]}});
    await assert.rejects(guarded({op:"undo"}),{code:"E_STALE_CONTEXT"});
    const draft = await until(s=>s.dirty && s.scene.entities.length===before+1);
    assert.equal(draft.scene.entities.find(e=>e.id===draft.selected).components.mesh_renderer.asset_id,version.asset_id);
    await act({op:"undo"});
    await until(s=>!s.dirty && s.scene.entities.length===before);
    const record = (await state()).assets.find(a=>a.asset_id===version.asset_id);
    const variants = join(project,record.variants);
    const material = JSON.parse(readFileSync(variants,"utf8"));
    material.materials[0].toon.bands[0] = 0.2;
    writeFileSync(variants,JSON.stringify(material));
    const refresh = await act({op:"refresh"});
    const stale = await until(s=>s.job.id===refresh.job && !s.busy);
    assert.equal(stale.job.status,"succeeded");
    assert(stale.assets.find(a=>a.asset_id===version.asset_id).stale);
    await assert.rejects(act({op:"scene",field:"create_asset",value:{asset_id:version.asset_id,
        translation:[1,0,0]}}),e=>e.code==="E_ASSET_STALE");
    await navigate({asset:first.id,version:version.id,detail:"model",expanded:true});
    const enabled = key=>s=>!client(s).pending &&
        s.controls.some(c=>c.id==="asset_studio."+key && c.enabled);
    await until(enabled("reimport"));
    assert((await read({asset:first.id})).assets[0].versions[0].stale);
    const cook = await act({op:"asset_reimport",asset_id:record.asset_id,expected_key:record.key});
    const done = await until(s=>s.job.id===cook.job && s.job.status!=="running");
    assert.equal(done.job.status,"succeeded");
    await until(enabled("place"));
    const rebound = (await read({asset:first.id})).assets[0];
    assert.equal(rebound.versions.length,first.versions.length);
    assert.equal(rebound.current,version.id);
    assert.equal(rebound.versions[0].asset_id,record.asset_id);
    assert.notEqual(rebound.versions[0].key,record.key);
    assert(!rebound.versions[0].stale);
    assert.deepEqual(readFileSync(join(project,"project.maha.json")),manifest);
    const visible = await until(s=>s.asset_studio.ui.controls.some(c=>c.id==="asset_studio.place"));
    assert(visible.panels.character.visible);
    await navigate({tab:"library",expanded:false});
    await until(s=>!s.busy);
    await act({op:"panel",panel:"character",visible:false});
    const hidden = await until(s=>!s.panels.character.visible);
    assert.deepEqual(hidden.asset_studio.ui.controls,[]);
    assert(!hidden.controls.some(c=>c.id.startsWith("asset_studio.")));
    assert.equal(hidden.asset_studio.ui.asset,first.id);
    assert.equal(hidden.renderer.errors,0);
    console.log("Asset Studio native workflow passed",workspace);
}

await runStudio(studio,workspace,["--project",project],test);
await runStudio(studio,workspace,["--project",project],async ({bridge,until})=>{
    await until(s=>s.asset_studio.library.revision>0);
    const db=await bridge({op:"asset_library",favorites:true});
    assert.equal(db.active_style,"pbr");
    assert.equal(db.assets[0].name,"변경된 모험가");
    assert.equal(db.queue.length,0);
    assert.equal(db.running,false);
});

// Reopen a pre-artwork library whose image failed validation before a GLB existed.
const index=join(project,".maha/studio/library.json");
const saved=JSON.parse(readFileSync(index,"utf8"));
const item="1".repeat(32), job="2".repeat(32);
saved.assets.push({id:item,name:"기본칼",category:"weapon",versions:[],current:"",tags:[],folder:""});
saved.queue.push({id:job,asset:item,name:"기본칼",kind:"generate",status:"failed",stage:"실패",
    category:"weapon",error:"발광 효과",group:job,attempt:1,count:1,style:saved.styles[0]});
writeFileSync(index,JSON.stringify(saved));
const dir=join(project,".maha/studio/jobs",job);
mkdirSync(dir,{recursive:true});
const scores=[84,83,83];
scores.forEach((_,i)=>copyFileSync(fixture,join(dir,"concept-"+i+".png")));
writeFileSync(join(dir,"attempt.json"), JSON.stringify({
    reports:scores.map(score=>({stage:"image",score,eligible:false}))
}));
await runStudio(studio,workspace,["--project",project],async ({act,bridge,until})=>{
    const nav={op:"asset_studio",action:"navigate",tab:"library",expanded:true,asset:item};
    await act(nav);
    const ready=await until(s=>!s.asset_studio.library.pending && s.asset_studio.ui.displayed_art?.endsWith("concept-2.png"));
    const db=await bridge({op:"asset_library",job});
    assert.equal(db.running,false);
    assert.equal(db.queue[0].status,"failed");
    assert.deepEqual(db.queue[0].artifacts.map(a=>a.score),scores);
    assert(!ready.controls.some(c=>c.id==="asset_studio.place" && c.enabled));
    const first=db.queue[0].artifacts[0].image;
    await act({...nav,detail:"art",art_image:first});
    await until(s=>s.asset_studio.ui.displayed_art===first);
    await act({...nav,tab:"queue"});
    await until(s=>s.controls.some(c=>c.id==="asset_studio.job."+job && c.enabled));
    console.log("Restored failed image attempts without generation or registration");
});
