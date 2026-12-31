import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import { cpSync, existsSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test, type TestContext } from "node:test";
import type { RecordValue } from "../agent/protocol.ts";
import { digest } from "./wiki/connection.ts";
import { handleWiki } from "./wiki/service.ts";
import { type Trigger } from "./wiki/sync.ts";
import { gameWiki } from "../agent/game_wiki.ts";

function game(t: TestContext) {
    const root = realpathSync.native(mkdtempSync(join(tmpdir(),"maha-service-")));
    const project = join(root,"Game"), directory = join(root,"Vault","Projects","달빛 정원");
    const old = process.env.MAHA_WIKI_HOME;
    process.env.MAHA_WIKI_HOME = join(root,"Settings");
    t.after(() => {
        if (old !== undefined) process.env.MAHA_WIKI_HOME = old;
        else delete process.env.MAHA_WIKI_HOME;
        assert.equal(realpathSync.native(root),root);
        rmSync(root,{recursive:true,force:true});
    });
    mkdirSync(project);
    mkdirSync(directory,{ recursive:true });
    mkdirSync(join(root,"Vault",".obsidian"));
    const preset = JSON.parse(readFileSync(new URL("../../presets/action.third_person.toon.preset.json",import.meta.url),"utf8"));
    const {schema_version, target, modules, bindings, settings, version} = preset;
    const id = randomUUID(), plan = join(directory,"검술.md");
    const document = {schema_version, target, modules, bindings, settings, name:"Game", project_id:id, preset:{id:preset.id,version}};
    const manifest = join(project,"project.maha.json");
    const save = () => writeFileSync(manifest,JSON.stringify(document));
    save();
    cpSync(new URL("../../presets/arena/arena.scene.json",import.meta.url),join(project,"primitive.scene.json"));
    writeFileSync(plan,"# 검술\r\n- [ ] 공격력 17\r\n");
    const trigger: Trigger = { event:"attach", revision:0, projectHash:digest(readFileSync(manifest)),parameters:{damage:10} };
    const call = (action:RecordValue, changes:Partial<Trigger> = {}) =>
        handleWiki({project,id,trigger:{...trigger,...changes},action});
    const attach = (share=true, local=false) => call({op:"attach", share, automatic:true, directory:local ? "" : directory});
    const request = (query:RecordValue) => call({op:"request",query});
    return {root,project,directory,plan,manifest,settings,save,id,trigger,call,attach,request};
}

test("offline and paused connections, revocation and project copies never imply consent", async t => {
    const f = game(t);
    assert.deepEqual(await f.call({op:"open"}),{connected:false});
    assert(!existsSync(join(f.project,"Wiki")));
    const initial = await f.attach(false);
    assert.equal(initial.notes,11);
    assert.equal(initial.share,false);
    await assert.rejects(f.request({op:"search"}),{code:"E_WIKI_PRIVATE"});
    const copy = join(f.root,"Copy");
    cpSync(f.project,copy,{recursive:true});
    assert.deepEqual(await handleWiki({project:copy,id:f.id,trigger:f.trigger,action:{op:"open"}}),{connected:false});
    const paused = await f.call({op:"settings",share:true,automatic:false});
    assert.equal(paused.paused,true);
    writeFileSync(f.plan,"# 검술\n- [ ] 공격력 10\n");
    assert.equal((await f.call({op:"sync"})).writes,0);
    assert.deepEqual((await f.call({op:"status"})).counts,initial.counts);
    assert.equal(((await f.request({op:"audit"})).counts as RecordValue).match,1);
    const result = await f.call({op:"manual"});
    assert(Number(result.writes)>0);
    assert.equal((result.counts as RecordValue).match,1);
    renameSync(f.directory,f.directory + ".offline");
    await assert.rejects(f.call({op:"settings",share:false,automatic:true}),{code:"E_WIKI_PATH"});
    await assert.rejects(f.request({op:"search"}),{code:"E_WIKI_PRIVATE"});
    assert.deepEqual(await f.call({op:"detach"}),{connected:false});
    assert(existsSync(join(f.directory+".offline","검술.md")));
});

test("stale panels and settings cannot change a second binding and restrictions survive broken project files", async t => {
    const f = game(t);
    const shared = await f.attach();
    const restricted = await f.call({op:"settings",automatic:true,share:false,expected_binding:shared.binding_id});
    assert.notEqual(shared.binding_id,restricted.binding_id);
    for (const action of [{op:"detach"}, {op:"panel", query:{op:"read",id:"검술"}},
        {op:"settings",automatic:false,share:true}])
        await assert.rejects(f.call({...action,expected_binding:shared.binding_id}), {code:"E_WIKI_BINDING_CHANGED"});
    assert.equal((await f.call({op:"status"})).share,false);
    await f.call({op:"settings",automatic:true,share:true});
    renameSync(f.manifest,f.manifest + ".offline");
    const revoked = await f.call({op:"settings",automatic:false,share:false});
    assert.equal(revoked.share,false);
    assert.equal(revoked.automatic,false);
    await assert.rejects(f.call({op:"settings",automatic:false,share:true}),{code:"E_WIKI_PROJECT"});
    assert.equal((await f.call({op:"status"})).share,false);
    assert.deepEqual(await f.call({op:"detach"}),{connected:false});
});

test("bounded AI references exclude metadata, comments and unrelated tasks and flag unreadable inputs", async t => {
    const f = game(t);
    writeFileSync(join(f.directory,"000비공개.md"),"- [ ] 개인 메모\n");
    writeFileSync(join(f.directory,"제외.md"),"x".repeat(513*1024));
    writeFileSync(f.plan,"---\nprivate: password\n---\n# 검술\n<!-- secret -->\n%% hidden %%\n- [ ] 공격력 17\n");
    const status = await f.attach();
    assert.equal(status.skipped,1);
    assert.equal(status.truncated,true);
    const context = await f.request({op:"context",query:"검술"});
    assert.doesNotMatch(JSON.stringify(context),/password|secret|hidden|개인 메모/);
    assert.match(JSON.stringify(context),/공격력 17/);
    assert.equal(context.truncated,true);
    assert.equal((await f.request({op:"audit"})).skipped,1);
    const other = await f.request({op:"context",query:"zzzzzzzzzz"});
    assert.doesNotMatch(JSON.stringify(other),/개인 메모|000비공개/);
    const source = digest(readFileSync(f.plan));
    writeFileSync(f.plan,"# 검술\n새로 쓴 기획\n");
    await assert.rejects(f.call({op:"panel",query:{op:"read",id:"검술"},line:2,hash:source}),{code:"E_WIKI_STALE"});
});

test("editor filters and paged MCP audit can open matching items after the first 60 rows", async t => {
    const f = game(t);
    writeFileSync(f.plan,"- [ ] 검술 연출 확인\n".repeat(999) + "- [ ] 공격력 10\n- [ ] 한도 초과\n");
    const status = await f.attach();
    assert.equal(status.total,1000);
    assert.equal(status.truncated,true);
    const page = await f.request({op:"audit",offset:999,limit:1});
    const row = (status.items as RecordValue[])[999];
    assert.equal(row.line,1000);
    assert.equal(row.status,"match");
    assert.equal((page.items as RecordValue[])[0].id,row.id);
    const selected = await f.call({op:"panel",query:{op:"read",id:row.source},hash:row.hash,line:row.line});
    assert.match(String(selected.selected),/공격력 10/);
    assert.equal((await f.call({op:"sync"})).writes,0);
});

test("locked updates reject stale hashes, markup, scope changes and writes to the planning document", async t => {
    const f = game(t);
    const input = readFileSync(f.plan);
    await f.attach();
    const guards = { expected_context:"current", expected_revision:0, expected_hash:"" };
    const update = { op:"update",title:"전투 결정",text:"두 번 공격",...guards };
    const attempts = await Promise.allSettled([f.request(update),f.request({...update,text:"세 번 공격"})]);
    assert.equal(attempts.filter(item => item.status === "fulfilled").length,1);
    const id = "MachStudio/05 개발/메모/전투 결정";
    const note = await f.request({op:"read",id});
    const link = await f.request({op:"link",from:id,to:"검술",...guards,expected_hash:note.hash});
    assert.notEqual(link.hash,note.hash);
    await assert.rejects(f.request({...update,expected_hash:note.hash}),{code:"E_WIKI_CONFLICT"});
    await assert.rejects(f.request({op:"link",from:"검술",to:id,...guards,expected_hash:digest(input)}),{code:"E_WIKI_CONFLICT"});
    for (const bad of [{title:".."}, {text:"![[other]]"}, {text:"<script>"}, {text:"file://secret"}, {directory:f.root},
        {text:"memo\r---"}, {text:"memo\u2028%%"}])
        await assert.rejects(f.request({...update,...bad}),{code:"E_ARGUMENT"});
    assert.deepEqual(readFileSync(f.plan),input);
    const panel = await f.call({op:"panel",query:{op:"read",id}});
    assert(!String(panel.body).includes("<!-- machstudio:"));
    assert.match(String(note.body),/<!-- machstudio:generated/);
    const focused = await f.call({op:"panel",query:{op:"read",id:"검술"},line:2});
    assert.match(String(focused.body),/▶ 2   - \[ \] 공격력 17/);
    await assert.rejects(f.call({op:"sync"},{revision:1}),{code:"E_WIKI_STALE"});
    f.settings.movement_speed = 9;
    f.save();
    await assert.rejects(f.request({op:"context",query:"검술"}),{code:"E_WIKI_STALE"});
    await assert.rejects(f.request({...update,title:"New"}),{code:"E_WIKI_STALE"});
});

test("standalone AgentHost consults only the active shared design and rechecks every referenced file", async t => {
    const f = game(t);
    const connect = () => gameWiki(f.project,JSON.parse(readFileSync(f.manifest,"utf8")),
        {revision:0,sha256:f.trigger.projectHash!,scene:null,lock:null},"검술 기획서에 맞춰");
    assert.equal(connect(),undefined);
    await f.attach(false);
    assert.equal(connect(),undefined);
    await f.call({op:"settings",share:true,automatic:true});
    const reference = await connect()!({damage:{enabled:true,value:10}});
    assert(JSON.stringify(reference.context).includes("공격력 17"));
    await reference.recheck();
    writeFileSync(f.plan,"# 검술\n- [ ] 공격력 23\n");
    await assert.rejects(reference.recheck(),{code:"E_WIKI_STALE"});
});

test("DX12 evidence expires when the current inspection cannot prove a successful run", async t => {
    const f = game(t);
    await f.attach();
    const receipt = { verified:true,project_id:f.id,revision:0,submitted_frames:5,run_id:randomUUID(),errors:0,software_adapter:false };
    for (const edit of [{project_id:randomUUID()},{revision:2},{submitted_frames:0},{software_adapter:true},{errors:1}])
        assert.equal((await f.call({op:"sync"},{verification:{...receipt,...edit}})).verified,false);
    assert.equal((await f.call({op:"sync"},{verification:receipt})).verified,true);
    assert.equal((await f.call({op:"sync"},{verification:receipt})).writes,0);
    assert.equal((await f.call({op:"open"})).verified,false);
    assert.match(String((await f.request({op:"read",id:"MachStudio/05 개발/검증 기록"})).body),/검증 기록이 없습니다/);
    assert.equal((await f.call({op:"open"})).writes,0);
});

function gitIn(cwd:string) {
    return (...args:string[]) => execFileSync("git",["-c","core.hooksPath=/dev/null","-c","core.autocrlf=false",
        "-c","user.name=Fixture","-c","user.email=test@example.invalid",...args],
        {cwd,windowsHide:true,encoding:"utf8"}).trim();
}

test("a real Git commit of the Wiki does not cause another tracked change", async t => {
    const f = game(t);
    const git = gitIn(f.project);
    git("init","-q","--initial-branch=main","--template=");
    git("switch","-q","-c","feature/전투");
    await f.attach(true,true);
    git("add",".");
    git("commit","-qm","Wiki baseline","--no-gpg-sign");
    const head = git("rev-parse","HEAD");
    const status = await f.call({op:"sync"});
    assert.equal(status.git,head);
    assert.equal(status.writes,0);
    assert.equal(git("status","--porcelain"),"");
    writeFileSync(join(f.project,"Wiki","01 기획서","게임 기획.md"),"- [ ] 카메라 3인칭\n");
    const changed = await f.call({op:"sync"},{event:"watch"});
    assert(Number(changed.writes)>0);
    const history = await f.request({op:"history"});
    assert.equal(history.total,2);
    assert(String(history.entries).includes(head.slice(0,12)));
    git("add",".");
    git("commit","-qm","Plan update","--no-gpg-sign");
    assert.equal((await f.call({op:"sync"})).writes,0);
    assert.equal(git("status","--porcelain"),"");
});

test("a linked game's Wiki records its own HEAD and reads packed refs without a commit loop", async t => {
    const f = game(t);
    const main = gitIn(f.project);
    main("-c","init.defaultRefFormat=files","init","-q","--initial-branch=main","--template=");
    main("add",".");
    main("commit","-qm","Base game","--no-gpg-sign");
    const project = join(f.root,"게임 작업");
    const branch = "feature/전투";
    main("worktree","add","-q","-b",branch,project);
    const git = gitIn(project);
    git("commit","-qm","Linked game","--allow-empty","--no-gpg-sign");
    const first = git("rev-parse","HEAD");
    assert.notEqual(first,main("rev-parse","HEAD"));
    const call = (action:RecordValue) => handleWiki({project,id:f.id,trigger:f.trigger,action});
    const history = async () => (await call({op:"request",query:{op:"history"}})).entries as string[];
    const overview = () => readFileSync(join(project,"Wiki","MachStudio","프로젝트 지도.md"),"utf8");
    const attached = await call({op:"attach",automatic:true,share:true,directory:""});
    assert.equal(attached.git,first);
    assert(overview().includes("게임 Git " + first.slice(0,12)));
    const initial = await history();
    assert.equal(initial.length,1);
    assert(initial[0].includes("Git " + first.slice(0,12)));

    git("add","Wiki");
    git("commit","-qm","Record Wiki","--no-gpg-sign");
    git("pack-refs","--all","--prune");
    const head = git("rev-parse","HEAD");
    assert.notEqual(first,head);
    assert(!existsSync(join(f.project,".git","refs","heads",branch)));
    assert(readFileSync(join(f.project,".git","packed-refs"),"utf8").includes(head + " refs/heads/" + branch));
    const status = await call({op:"sync"});
    assert.equal(status.git,head);
    assert.equal(status.writes,0);
    assert.deepEqual(await history(),initial);
    assert(overview().includes("게임 Git " + first.slice(0,12)));
    assert.equal(git("status","--porcelain"),"");

    writeFileSync(join(project,"Wiki","01 기획서","게임 기획.md"),"- [ ] 공격력 10\n");
    assert(Number((await call({op:"sync"})).writes)>0);
    const updated = await history();
    assert.equal(updated.length,2);
    assert(updated[0].includes("Git " + head.slice(0,12)));
    assert(overview().includes("게임 Git " + head.slice(0,12)));
    assert.equal(updated[1],initial[0]);
    assert.equal((await call({op:"sync"})).writes,0);
    assert.equal(git("rev-parse","HEAD"),head);
});
