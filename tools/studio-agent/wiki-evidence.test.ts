import assert from "node:assert/strict";
import { createHash, randomUUID } from "node:crypto";
import { linkSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test, type TestContext } from "node:test";
import { collectEvidence, describeChanges, audit, systemNotes } from "./wiki/evidence.ts";
import { evidenceFiles } from "./wiki/evidence-files.ts";

function fixture(t: TestContext) {
    const temp = realpathSync.native(mkdtempSync(join(tmpdir(), "mach-wiki-project-")));
    t.after(() => {
        assert.equal(realpathSync.native(temp), temp);
        rmSync(temp, { recursive: true, force: true });
    });
    const root = join(temp, "한글 프로젝트");
    function write(file: string, data: unknown) {
        const path = join(root, file);
        mkdirSync(dirname(path), { recursive: true });
        const bytes = JSON.stringify(data, null, 2) + "\n";
        writeFileSync(path, bytes);
        return createHash("sha256").update(bytes).digest("hex");
    }
    const scene = JSON.parse(readFileSync(new URL("../../presets/arena/arena.scene.json", import.meta.url), "utf8"));
    const source = write("primitive.scene.json", scene);
    const preset = (name: string) => JSON.parse(readFileSync(new URL("../../presets/" + name + ".preset.json", import.meta.url), "utf8"));
    const project = preset("action.third_person.toon");
    const id = randomUUID();
    function save(profile = project) {
        const { schema_version, target, modules, bindings, settings, version } = profile;
        return write("project.maha.json", {
            schema_version, target, modules, bindings, settings, name: "한글 프로젝트", project_id: id,
            preset: { id: profile.id, version }
        });
    }
    save();
    return { temp, root, id, preset, scene, source, project, write, save, read: () => collectEvidence(root) };
}

const design = (body: string) => [{ id: "01 기획/기본 규칙", title: "기본 규칙", body }];
const invalid = { code: "E_WIKI_EVIDENCE" };

test("native game wiki records game values, roles and Luau digests without placeholder combat or source text", async t => {
    const f = fixture(t);
    const values = { timer:30, scoreRule:"return function() return 1979 end" };
    const id = f.scene.entities[0].id;
    f.project.settings.project_sections = { "studio.game": { version:1, data:{
        target:"MyGame", roles:{ hero:{entity:id,required:true} }, values,
        fields:[
            { key:"timer",type:"integer",min:5,max:90,default:30,label:"제한 시간",group:"경기" },
            { key:"scoreRule",type:"luau",default:values.scoreRule,label:"점수",group:"[[규칙]]" }
        ]
    } } };
    f.save();
    const first = await collectEvidence(f.root, { damage:10, movement_speed:5 });
    assert.equal(first.facts["game.values.timer"],30);
    assert.equal(first.facts["game.roles.hero"],id);
    assert.equal(first.facts["game.rules.scoreRule.sha256"],createHash("sha256").update(values.scoreRule).digest("hex"));
    assert.equal(first.facts["settings.movement_speed"],undefined);
    assert.equal(first.facts["settings.combat.rules.damage"],undefined);
    const notes = JSON.stringify(systemNotes(first));
    assert.match(notes,/경기 · 제한 시간/);
    assert.match(notes,/hero/);
    assert.doesNotMatch(notes,/\[\[규칙\]\]|gameplay_update|settings\.combat|return 1979/);
    assert.ok(!JSON.stringify(first).includes(values.scoreRule));
    assert.equal(audit(first,design("- [ ] 시간 <!-- mach:game.values.timer = 30 -->")).items[0].status,"match");
    values.timer = 45;
    f.save();
    assert.match(describeChanges(await f.read(),first).join(" "),/제한 시간 .*30.*45/);
});

test("unambiguous Korean goals use the saved engine's resolved values, ignoring drafts and arbitrary numbers", async t => {
    const f = fixture(t);
    const evidence = await collectEvidence(f.root, { damage:10, movement_speed:58, camera_distance:4, secret:"private" });
    const items = design(["이동 속도 5 m/s", "공격력 17", "카메라 거리 4 m", "카메라 3인칭", "렌더링 툰",
        "적 체력 100", "공격력 7 이상", "공격력 20 <!-- disabled -->", "카메라 거리 4 km", "이동 속도 5"]
        .map(s => "- [ ] " + s).join("\n"));
    const result = audit(evidence, items);
    assert.equal(evidence.facts["settings.module_settings.secret"], undefined);
    assert.equal(evidence.facts["settings.movement_speed"], 5);
    assert.match(result.items[1].reason, /모듈 적용값 10/);
    assert.equal(result.items[1].status, "mismatch");
    assert.deepEqual(result.items.slice(2,5).map(i => i.status), ["match","match","match"]);
    assert(result.items.slice(6).every(item => item.status === "review"));
    const off = await collectEvidence(f.root, { damage:null });
    assert.match(audit(off, items).items[1].reason, /비활성/);
});

test("six native action presets give stable evidence without local receipts or resolved lock files", async t => {
    const f = fixture(t);
    for (const camera of ["first_person", "third_person", "top_down"]) {
        for (const style of ["pbr", "toon"]) {
            f.save(f.preset("action." + camera + "." + style));
            const e = await f.read();
            assert.equal(e.revision, 0);
            assert.equal(e.id, f.id);
            assert.equal(e.facts["scene.entities"], 30);
            assert.equal(e.facts["bindings.camera.primary"], "maha.camera." + camera);
            assert.equal(e.facts["bindings.render.style"], "maha.render." + style);
            assert.equal(e.facts["player.health"], 100);
            assert.equal(e.facts["enemy.health"], 30);
            assert.equal(e.facts["settings.movement_speed"], 5);
            assert.equal(e.facts["player.has_weapon"], false);
            assert.equal(e.sceneHash, f.source);
            assert.equal(e.fingerprint, (await f.read()).fingerprint);
            assert.deepEqual(describeChanges(e, JSON.parse(JSON.stringify(e))), []);
        }
    }
});

test("locked modules and engine pins have separate sources, and stale bindings are refused", async t => {
    const f = fixture(t);
    const baseline = await f.read();
    const lock = {
        project_profile: f.project.id, target: f.project.target,
        bindings: Object.fromEntries(Object.entries(f.project.bindings).map(([slot, provider]) => [slot, { provider }])),
        modules: [...f.project.modules, { id: "maha.animation", version: "0.1.0" }]
    };
    f.write("modules.lock.json", lock);
    f.write("engine.maha.json", { version: "0.1.0+dev", source_revision: "a".repeat(40), source_hash: "b".repeat(64), engine_api: 1 });
    const e = await f.read();
    assert.notEqual(e.fingerprint, baseline.fingerprint);
    assert.equal(e.facts["engine.version"], "0.1.0+dev");
    assert.equal(e.modules.at(-1)?.direct, false);
    const d = design('- [ ] 애니메이션 <!-- mach:module = "maha.animation" -->');
    assert.equal(audit(baseline, d).counts.review, 1);
    assert.equal(audit(e, d).counts.match, 1);
    lock.bindings["camera.primary"].provider = "maha.camera.top_down";
    f.write("modules.lock.json", lock);
    await assert.rejects(f.read(), invalid);
});

test("committed scene edits, prefabs, equipment, motion and event links use saved values and omit scripts and prompts", async t => {
    const f = fixture(t);
    const previous = await f.read();
    const [actor, weapon] = f.scene.entities;
    const asset = randomUUID();
    actor.name = "주인공";
    actor.components.transform.translation[0] = 2.25;
    weapon.components.mesh_renderer = { asset_id: asset };
    const bytes = JSON.stringify(f.scene, null, 2) + "\n";
    const digest = createHash("sha256").update(bytes).digest("hex");
    f.write("scenes/" + digest + ".scene.json", f.scene);
    const settings = f.project.settings;
    settings.scene_snapshot = { source_sha256: f.source, sha256: digest };
    settings.editor = { prefabs: { sources: { [actor.id]: { instances: { [randomUUID()]: {} } } } } };
    settings.character_presentation.loadout = { actor: actor.id, weapon: weapon.id };
    settings.combat.animation.motion_set = { hand_joint: 9 };
    settings.combat.gameplay = "--!strict\n-- DO_NOT_COPY_SOURCE";
    settings.combat.effects = [{ id: "mach_player_slash", trigger: "player_slash", enabled: true, loop: false }];
    settings.project_sections = {
        "studio.creative": {
            version: 1, data: {
                weapon: { asset_id: asset, model: { shape: "sword", method: "blender", size: 1.1, prompt: "DO_NOT_COPY_PROMPT" } },
                effects: { slash: { style: "slash", arc: 158, color: "#10CFDA" } },
            }
        }
    };
    const projectHash = f.save();
    f.write(".maha/revision.json", { revision: 3, history: [{ revision: 3, action: "undo", project_sha256: projectHash }] });
    const registry = ".maha/assets/records/" + asset + ".json";
    f.write(registry, { asset_id: asset, source: "assets/검.glb", key: "a".repeat(64) });
    const e = await f.read();
    assert.equal(e.action, "undo");
    assert.equal(e.revision, 3);
    assert.equal(e.sceneHash, digest);
    assert.equal(e.facts["player.weapon"], asset);
    assert.equal(e.facts["animation.hand_joint"], 9);
    assert.equal(e.facts["prefab.instances"], 1);
    assert.equal(e.facts["weapon.method"], "blender");
    assert.equal(e.facts["assets.registered"], 1);
    const changes = describeChanges(e, previous).join("\n");
    assert.match(changes, /주인공|객체 변경|무기 연결/);
    assert.doesNotMatch(JSON.stringify(e), /DO_NOT_COPY/);
    const notes = systemNotes(e);
    assert.equal(notes.length, 4);
    for (const note of notes) {
        assert.ok(note.body.startsWith("# " + note.name.split("/").at(-1)));
        assert.match(note.body, /\[\[프로젝트 지도\]\]/);
        assert.doesNotMatch(note.body, /DO_NOT_COPY/);
    }
    assert.match(notes.at(-1)!.body, /player_slash.*158°/);
    assert.match(notes.at(-1)!.body, /assets\/검\.glb/);
    const result = audit(e, design([
        '- [ ] 검격 <!-- mach:effect = "player_slash" -->',
        '- [x] 플레이어 <!-- mach:entity = "주인공" -->',
        '- [ ] 무기 <!-- mach:asset = "' + asset + '" -->',
        '- [ ] 프리팹 <!-- mach:prefab.instances = 1 -->',
        '- [ ] 검 <!-- mach:weapon.shape = "sword" -->',
    ].join("\n")));
    assert.equal(result.counts.match, 5);
    f.write(registry, { asset_id: asset, source: "assets/검.glb", key: "b".repeat(64) });
    const next = await f.read();
    assert.notEqual(next.fingerprint, e.fingerprint);
    const changed = describeChanges(next, e);
    assert.equal(changed.length, 1);
    assert.match(changed[0], /에셋 등록 정보 변경 .*assets\/검\.glb/);
    settings.project_sections["studio.creative"].data.effects.slash.arc = 190;
    f.save();
    assert.match(describeChanges(await f.read(), next).join("\n"), /이펙트 .*player_slash.*158°.*190°/);
    f.write("scenes/" + digest + ".scene.json", {});
    await assert.rejects(f.read(), invalid);
});

test("requirements are checked against explicit facts and never infer completion from check marks or text", async t => {
    const f = fixture(t);
    const e = await f.read();
    const result = audit(e, design([
        "---", "- [ ] front matter", "---",
        "~~~md", "- [ ] sample", "~~~",
        "<!--", "- [ ] comment", "-->",
        '- [x] 이동 속도 <!-- mach:settings.movement_speed = 6 -->',
        '* [ ] 스타일 <!-- mach:bindings.render.style = "maha.render.toon" -->',
        '  + [x] 없는 물체 <!-- mach:entity = "폭탄" -->',
        '1. [ ] 모듈 확장 <!-- mach:engine -->',
        '- [x] 애니메이션이 자연스럽다',
        '- [ ] 판정 보류 <!-- mach:movement_speed = 5 -->',
        '- [ ] 문자열 숫자 <!-- mach:player.health = "100" -->',
        '- [ ] 유효하지 않은 조건 <!-- mach:constructor = true -->',
        '- [ ] 임의 실행 금지 <!-- mach:scene.entities = eval("do not run") -->',
        "%%", "- [ ] 옵시디언 메모", "%%",
        "\x60\x60\x60text", '- [ ] 예시 <!-- mach:enemy.health = 30 -->', "\x60\x60\x60",
    ].join("\r\n")));
    assert.deepEqual(result.counts, { match: 1, missing: 1, mismatch: 1, review: 5, engine: 1 });
    assert.equal(result.items[0].line, 10);
    assert.equal(result.items[0].checked, true);
    assert.equal(result.items[0].status, "mismatch");
    assert.match(result.markdown, /저장 5 .*기획 6/);
    assert.match(result.markdown, /\[\[01 기획\/기본 규칙\]\] 10행/);
    assert.doesNotMatch(result.markdown, /eval|%/);
    assert.equal(result.truncated, false);
    assert.equal(audit(e, []).items.length, 0);
});

test("retains combat, module and lighting overrides and selects the rig of the current model", async t => {
    const f = fixture(t);
    const settings = f.project.settings;
    const actor = f.scene.entities[0];
    const mesh = actor.components.mesh_renderer.asset_id;
    settings.character_presentation.loadout = { actor: actor.id, weapon: null };
    settings.project_sections = {
        "studio.creative": { data: {
            avatar: { asset_id: randomUUID(), motion: { style: "sword" } },
            rigs: { [mesh]: { recipe: { asset_id: mesh, motion: { style: "punch", cadence: 1.25 } } } },
        }, version: 1 },
    };
    settings.module_settings = { movement_mode: "arrows", camera_distance: 4.5, custom: "DO_NOT_COPY_PRIVATE" };
    settings.combat.rules = { damage: 9, windup_ticks: 14, reach_m: 1.5 };
    settings.toon = { shadow_strength: 0.3 };
    f.save();
    const e = await f.read();
    assert.equal(e.facts["animation.style"], "punch");
    assert.equal(e.facts["settings.module_settings.movement_mode"], "arrows");
    assert.equal(e.facts["settings.module_settings.camera_distance"], 4.5);
    assert.equal(e.facts["settings.combat.rules.windup_ticks"], 14);
    assert.equal(e.facts["settings.combat.rules.reach_m"], 1.5);
    assert.equal(e.facts["settings.toon.shadow_strength"], 0.3);
    assert.doesNotMatch(JSON.stringify(e), /DO_NOT_COPY_PRIVATE/);
});

test("generated Markdown has bounded size and does not turn untrusted labels into links or HTML comments", async t => {
    const f = fixture(t);
    const injected = "[[금지]] | ![foo](file://a)\n<!-- injection --> <img src=x>\u202e";
    f.scene.entities[0].name = injected;
    f.write("primitive.scene.json", f.scene);
    const e = await f.read();
    const docs = design(("- [ ] " + injected.split("\n")[0] + "한".repeat(90) + "\n").repeat(1001));
    docs[0].id = "기획]] [[금지";
    const result = audit(e, docs);
    assert.equal(result.truncated, true);
    assert.equal(result.counts.review, 1000);
    for (const md of [...systemNotes(e).map(n => n.body), result.markdown]) {
        assert.doesNotMatch(md, /\[\[금지|!\[foo\]|file:\/\/|<!--|<img|\u202e/);
        assert.ok(Buffer.byteLength(md) < 65536);
    }
});

test("rejects in-progress publishing, changed input and path escapes without disclosing unrelated data", async t => {
    const f = fixture(t);
    const probe = await evidenceFiles(f.root);
    await probe.json("project.maha.json", 1 << 20);
    f.project.settings.movement_speed = 14;
    f.save();
    await assert.rejects(probe.finish(), { code: "E_WIKI_BUSY" });
    await assert.rejects(probe.json("../outside.json", 512), invalid);
    f.project.settings.scene_snapshot = { source_sha256: f.source, sha256: "../outside" };
    f.save();
    await assert.rejects(f.read(), invalid);
    f.write(".maha/pending.json", {});
    await assert.rejects(f.read(), { code: "E_WIKI_BUSY" });
});

test("blocks junctions inside the project and hard-linked metadata", async t => {
    const f = fixture(t);
    const target = join(f.temp, "다른 프로젝트");
    mkdirSync(target);
    writeFileSync(join(target, "revision.json"), '{"revision":45}');
    symlinkSync(target, join(f.root, ".maha"), process.platform === "win32" ? "junction" : "dir");
    await assert.rejects(f.read(), invalid);
    rmSync(join(f.root, ".maha"));
    linkSync(join(target, "revision.json"), join(f.root, "engine.maha.json"));
    await assert.rejects(f.read(), invalid);
});
