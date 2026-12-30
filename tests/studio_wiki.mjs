import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { randomUUID } from "node:crypto";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { runStudio } from "./studio_session.mjs";
import { guard } from "../tools/studio-agent/commands.ts";
import { handleWiki } from "../tools/studio-agent/wiki/service.ts";

const [studio, cli] = process.argv.slice(2, 4).map(p => resolve(p));
const live = process.argv.includes("--live"); // Opt-in only. CTest never calls a model.
const root = realpathSync.native(mkdtempSync(join(process.cwd(), "wiki-")));
const space = join(root, "Games");
const project = join(space, "Moon");
const book = join(root, "Vault", "Projects", "달빛 정원");
const fixture = join(book, "기획서", "검술.md");
process.env.MAHA_WIKI_HOME = join(root, "Device");
mkdirSync(join(root, "Vault", ".obsidian"), { recursive:true });
mkdirSync(join(book, "기획서"), { recursive:true });
const design = [
    "# 검술", "정원 수호자의 기본 공격력 목표는 17이다. 별빛 유리검은 [[보물]]과 연결된다.",
    "- [ ] 검술 기본 공격력 <!-- mach:settings.combat.rules.damage = 17 -->",
    "- [ ] 보상 상자 배치 <!-- mach:entity = \"별빛 상자\" -->",
    "- [x] 이동 속도 <!-- mach:settings.movement_speed = 5 -->",
    "- [ ] 손맛은 실제 플레이로 확인", "- [ ] 잔디 물리 모듈 <!-- mach:engine -->", "",
].join("\r\n");
writeFileSync(fixture, design);
writeFileSync(join(book, "보물.md"), "# 보물\n\n보상은 [[검술]]을 참고한다.");
console.log("Wiki evidence", root);
const agent = name => fileURLToPath(new URL("../tools/studio-agent/" + name + ".ts", import.meta.url));
const launch = (exe, args, input, timeout = 30000) => {
    const result = spawnSync(exe, args, { input, windowsHide:true, encoding:"utf8", timeout, maxBuffer:64 << 20 });
    if (result.error) throw result.error;
    assert.equal(result.status, 0, result.stderr.slice(-800) + " " + result.stdout.slice(-1200));
    return result.stdout;
};
const pipe = (session, requests) => {
    const messages = [
        { id:1, method:"initialize", params:{protocolVersion:"2025-11-25"} },
        { method:"notifications/initialized" },
        ...requests.map(([name,args], i) => ({
            id:i+2, method:"tools/call", params:{ name:"wiki_" + name, arguments:args ?? {} }
        }))
    ];
    const input = messages.map(m => JSON.stringify({ jsonrpc:"2.0", ...m })).join("\n") + "\n";
    return launch(process.execPath, [agent("mcp"), "--pipe", session], input, 80000)
        .trim().split("\n").slice(1).map(line => {
            const response = JSON.parse(line);
            assert(response.result && !response.result.isError, line.slice(0, 340));
            return response.result.structuredContent;
        });
};
const settled = ctx => ctx.until(s => !s.busy && !s.wiki.pending);
const capture = async (ctx, name) => {
    const ss = await ctx.bridge({op:"screenshot"});
    writeFileSync(join(root,name+".png"),Buffer.from(ss.data,"base64"));
};

launch(cli, ["project","create", project, "--preset","action.third_person.toon","--target","windows-x64"]);
const manifest = () => JSON.parse(readFileSync(join(project, "project.maha.json"), "utf8"));
const id = manifest().project_id;
const fields = JSON.parse(launch(cli, ["project", "inspect", "--project", project])).result.parameters;
const parameters = Object.fromEntries(Object.entries(fields).map(([name, f]) => [name, f.enabled ? f.value : null]));
const scope = {project, id, trigger:{event:"attach",revision:0,parameters}};
const savedDamage = () => manifest().settings.combat.rules?.damage ?? parameters.damage;
const first = await handleWiki({...scope, action:{op:"attach", directory:book, automatic:true, share:true}});
assert.deepEqual(first.counts,{match:1,missing:1,mismatch:1,review:1,engine:1});
let receipt;
await runStudio(studio, space, ["--project",project,"--reset-layout"], async ctx => {
    let state = await settled(ctx);
    assert(state.wiki.connected && !state.wiki.error, JSON.stringify(state.diagnostics));
    assert.equal(state.game_project.status, "unversioned");
    assert.equal(existsSync(join(project,"engine.maha.json")), false);
    assert.equal(state.wiki.writes, 0);
    const [find, read, graph, log, report] = pipe(ctx.session, [
        ["search",{query:"유리검"}], ["read",{id:"기획서/검술"}], ["graph",{id:"보물"}], ["history"], ["audit"],
    ]);
    assert(find.hits.some(h => h.id === "기획서/검술"));
    assert.equal(read.body, design);
    assert(graph.nodes.some(n => n.id === "기획서/검술"));
    assert.equal(log.total, 1);
    assert.deepEqual(report.counts,first.counts);
    await ctx.act({op:"panel",panel:"wiki",visible:true});
    await ctx.until(s => s.panels.wiki.visible);
    await settled(ctx);
    await capture(ctx,"audit");
    const [memo] = pipe(ctx.session, [["update",{...guard(await ctx.state()),title:"전투 결정",text:"근접 전투를 기준으로 조정",expected_hash:""}]]);
    await settled(ctx);
    const [link] = pipe(ctx.session, [["link",{...guard(await ctx.state()),from:memo.id,to:"기획서/검술",expected_hash:memo.hash}]]);
    assert.notEqual(link.hash,memo.hash);
    await settled(ctx);
    await assert.rejects(ctx.bridge({op:"wiki",query:{op:"update",...guard(await ctx.state()),title:"전투 결정",text:"낡은 메모",expected_hash:memo.hash}}),{code:"E_WIKI_CONFLICT"});
    await assert.rejects(ctx.bridge({op:"wiki",query:{op:"attach",directory:root}}),{code:"E_ARGUMENT"});
    const beforeEdit = await ctx.state();
    if (live) {
        const response = JSON.parse(launch(process.execPath,[agent("cli"),"--pipe",ctx.session,"ask","--effort","medium"],
            "검술 기획서에서 지정한 정원 수호자의 기본 공격력 목표를 읽어 현재 프로젝트의 전투 기본 공격력(damage)을 그 값으로 설정해 줘. profile 명령으로 공격력만 바꿔 줘.",180000));
        assert(response.result?.wiki_sources?.includes("기획서/검술"));
        assert.equal(response.result.command.damage,17);
        console.log("Codex connected",JSON.stringify({source:response.result.wiki_sources,command:response.result.command,
            effort:response.result.provider.reasoning_effort}));
    } else await ctx.act({op:"profile",damage:17});
    state = await ctx.state();
    assert(state.dirty);
    assert.equal(savedDamage(),10);
    assert.equal(pipe(ctx.session,[["audit"]])[0].counts.mismatch,1);
    await assert.rejects(ctx.bridge({op:"wiki",query:{op:"link",...guard(beforeEdit),from:memo.id,to:"보물",expected_hash:link.hash}}),{code:"E_STALE_CONTEXT"});
    console.log("draft excluded, MCP and context guards passed");
    await ctx.job({op:"save"});
    const check = async (revision, damage, count) => {
        const s = await settled(ctx);
        assert(!s.wiki.error, JSON.stringify(s.diagnostics));
        assert.equal(s.revision,revision);
        assert.equal(s.wiki.revision,revision);
        assert.equal(savedDamage(),damage);
        assert.equal(s.wiki.counts.match,count);
        assert.equal(readFileSync(fixture,"utf8"),design);
        const [history] = pipe(ctx.session,[["history"]]);
        assert(history.entries[0].includes("r" + revision + " ·"));
        assert.equal(s.verification.verified,true);
        assert(s.wiki.verified, JSON.stringify(s.verification));
        console.log(JSON.stringify({revision,damage,counts:s.wiki.counts,history:history.total,proof:s.verification}));
    };
    await check(1,17,2);
    await ctx.job({op:"undo"});
    await check(2,10,1);
    await ctx.job({op:"redo"});
    await check(3,17,2);
    await ctx.act({op:"play"});
    const game = await ctx.until(s => s.mode === "playing" && s.runtime.tick > 8 && s.runtime.gpu.submitted_frames > 0);
    assert.equal(game.runtime.gpu.errors,0);
    assert.equal(game.runtime.gpu.software_adapter,false);
    await capture(ctx,"play");
    await ctx.act({op:"stop"});
    await ctx.until(s=>s.mode==="stopped" && !s.wiki.pending);
    const saved = await ctx.state();
    const history = pipe(ctx.session,[["history"]])[0];
    const bad = {op:"gameplay",expected_sha256:saved.gameplay.sha256,source:"--!strict\nreturn this_is_not_a_game"};
    await ctx.job(bad,"failed");
    assert.deepEqual(pipe(ctx.session,[["history"]])[0],history);
    await capture(ctx,"saved");
    receipt = await settled(ctx);
    assert.equal(receipt.revision,3);
    console.log("DX12 play and failed-change preservation",game.runtime.gpu.adapter,game.runtime.tick);
});
await runStudio(studio, space, ["--project",project],async ctx => {
    let state = await settled(ctx);
    assert.equal(state.wiki.revision,3);
    assert.equal(state.wiki.counts.match,2);
    assert.equal(state.wiki.writes,0);
    const [graph] = pipe(ctx.session,[["graph",{id:"기획서/검술"}]]);
    assert(graph.nodes.some(n=>n.title==="전투 결정"));
    await ctx.job({op:"create_project",name:"Island",preset:"action.first_person.toon",target:"windows-x64",
        fields:{},request_id:randomUUID(),wiki:true});
    state = await settled(ctx);
    assert.equal(state.game_project.status,"current");
    assert(state.wiki.connected && state.wiki.local && !state.wiki.share && !state.wiki.error,JSON.stringify(state.diagnostics));
    assert(existsSync(join(space,"Island","Wiki","MachStudio","프로젝트 지도.md")));
    await assert.rejects(ctx.bridge({op:"wiki",query:{op:"read",id:"기획서/검술"}}), {code:"E_WIKI_PRIVATE"});
    assert.equal(readFileSync(fixture,"utf8"),design);
    console.log("restart, privacy and second project isolation passed");
});
