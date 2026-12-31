import assert from "node:assert/strict";
import { test } from "node:test";
import { checkedAction, checkedCliAction, checkedLibrary, checkedProposal, gameProposalSchema,
    guard, proposalSchema, scriptProposalSchema } from "./commands.ts";

const entity = "00000000-0000-0000-0000-000000000110";
const other = "00000000-0000-0000-0000-000000000111";
const state = {
    revision: 5, context: "session-4", selected: entity,
    scene: { entities: [{ id: entity }, { id: other }] },
};
const action = (command: unknown) => ({ ...guard(state), command });
const scene = (field: string, value: unknown) => ({ op: "scene", entity, field, value });

const palette = {primary:"#18d7b3", secondary:"#FFC132", accent:"#152743"};
const sword = {method:"blender",category:"weapon",shape:"sword",prompt:"비취빛 검", ...palette,size:1,detail:"ornate",seed:123};
const slash = {style:"slash", trigger:"slash", color:palette.primary, accent:palette.secondary, duration:.45,
    intensity:1,density:1,scale:1,loop:false,seed:42,arc:130,tilt:18,offset:null,prompt:null};
const motion = {style:"sword",weight:.5,stride:1,breath:.5,reach:.54,cadence:1,idle_seconds:3,jump_height:.4,edits:[],take:null};
const compose = { op:"compose",entity,source:null,avatar:{method:"atlas",...palette},weapon:sword,props:[],motion,effects:[slash] };
const stopped = {...state,mode:"stopped",busy:false,dirty:false,creation:{allow_art:false,takes:[]},
    scene:{entities:[{id:entity,components:{character_motor:{}}}]},
    settings:{arena:{enemy:other}},gameplay:{id:"gameplay",sha256:"1".repeat(64)}};

test("only an exact coincident reflection may be dropped from an AI design", () => {
    const core = { kind:"cylinder",center:[0,.19,-.03],size:[.1,.1,.18],rotation:[90,0,0],material:"steel",mirror:true };
    const wing = { ...core,kind:"box",center:[-.3,0,0] };
    const drone = { ...sword,method:"kit",shape:null,category:"prop",parts:[core,wing] };
    const command = {...compose,props:[{name:"Scout",translation:[1,2,1],replace:null,model:drone}]};
    const checked = checkedProposal({command},stopped,true);
    assert.deepEqual((checked.props as typeof command.props)[0].model.parts,[{...core,mirror:false},wing]);
    assert.equal(core.mirror,true);
    assert.throws(()=>checkedAction(action({...checked,props:command.props})), {code:"E_UNSUPPORTED"});
    core.rotation[2] = 35;
    assert.throws(()=>checkedProposal({command},stopped,true), {code:"E_UNSUPPORTED"});
});

test("one proposal builds a guarded recipe, without granting the model file or usage permissions", () => {
    const accepted = checkedProposal({command:compose},stopped,true);
    assert.equal(accepted.expected_sha256,stopped.gameplay.sha256);
    assert.equal(accepted.allow_art,false);
    assert.match(String(accepted.request_id),/^[0-9a-f-]{36}$/);
    assert.deepEqual(checkedAction(action(accepted)).command,accepted);
    for (const patch of [{allow_art:true},{expected_sha256:"1".repeat(64)},{request_id:other},
        {motion:{...motion,_source:"c:/project/hero.glb"}},{weapon:{...sword,script:"source()"}},
        {avatar:{method:"blender",category:"character"}},{motion:{...motion,cadence:1.5}}])
        assert.throws(()=>checkedProposal({command:{...compose,...patch}},stopped,true),{code:"E_PROTOCOL"});
    for (const changed of [{dirty:true},{busy:true},{mode:"playing"},{script_draft:"--!strict"},
        {settings:{arena:{enemy:entity}}}])
        assert.throws(()=>checkedProposal({command:compose},{...stopped,...changed},true),{code:"E_UNSUPPORTED"});
    assert.throws(()=>checkedProposal({command:compose},stopped,false),{code:"E_PROTOCOL"});
    assert.equal(checkedProposal({command:compose}, stopped, false, true).source, null);
    assert.throws(() => checkedProposal({command:{...compose,source:"--!strict\nreturn {}"}},stopped,false,true),
        {code:"E_PROTOCOL"});
});

test("composition checks capture provenance, per-slot effects, consent and active selection", () => {
    const take={sha256:"3".repeat(64),slot:"walk"};
    const image={...sword,method:"pixal",shape:null};
    const custom={...slash,style:"custom",arc:null,tilt:null,prompt:"고대 마법진"};
    for (const change of [{entity:other},{weapon:image},{effects:[custom]},{effects:[slash,slash]},
        {effects:[{...slash,loop:true}]},{motion:{...motion,take}},{weapon:other},
        {motion:{...motion,edits:[{clip:"attack",channel:"r_wrist",at:.5,radius:.2,offset:[0,.15,0]}]}}])
        assert.throws(()=>checkedProposal({command:{...compose,...change}},stopped,true),{code:"E_UNSUPPORTED"});
    const request = {...compose,weapon:image,effects:[custom],motion:{...motion,take}};
    const allowed = checkedProposal({command:request},{...stopped,creation:{allow_art:true,takes:[take]}},true);
    assert.equal(allowed.allow_art,true);
    const prop = {name:"선택한 모델",translation:[0,0,0],replace:other,model:sword};
    assert.throws(()=>checkedProposal({command:{...compose,props:[prop]}},stopped,true),{code:"E_SELECTION"});
});

test("asset actions allow project inputs and keep provider calls out of chat proposals", () => {
    const item = {category:"prop",image:"assets/참조.png",count:2};
    const enqueue = {op:"asset_studio",action:"enqueue",items:[item],start:false};
    assert.deepEqual(checkedAction(action(enqueue)), action(enqueue));
    for (const data of [{count:0},{count:1.5},{count:100},{image:"../x.png"},{image:"D:/a.png"},
        {image:"https://example.com/a.png"},{image:"//host/a.jpg"},{provider:"api"}]) {
        assert.throws(()=>checkedAction(action({...enqueue,items:[{...item,...data}]})),{code:"E_ARGUMENT"});
    }
    for (const command of [enqueue,{op:"asset_studio",action:"run"},
        {op:"asset_studio",action:"preview_style",category:"prop",prompt:"사과"}]) {
        assert.throws(()=>checkedProposal({command},state),{code:"E_PROTOCOL"});
    }
    for (const command of [{op:"asset_studio",action:"navigate",tab:"library"},
        {op:"asset_studio",action:"preview",options:{mode:"uv"}}]) {
        assert.deepEqual(checkedProposal({command},state),command);
    }
    const command = {op:"scene",field:"create_asset",value:{asset_id:entity,translation:[0,0,0]}};
    assert.deepEqual(checkedProposal({command},{...state,assets:[{asset_id:entity,stale:false}]}),command);
    assert.throws(()=>checkedProposal({command},{...state,assets:[{asset_id:entity,stale:true}]}),{code:"E_ARGUMENT"});
});

test("library navigation clears filters and validates preview controls before dispatch", () => {
    const filters = { search: "", category: "", folder: "", favorites: false };
    assert.deepEqual(checkedLibrary(filters), filters);
    const navigate = { op: "asset_studio", action: "navigate", ...filters };
    assert.deepEqual(checkedAction(action(navigate)), action(navigate));
    const art = { ...navigate, detail: "art", art_image: ".maha/studio/jobs/a/concept-0.png" };
    assert.deepEqual(checkedAction(action(art)), action(art));
    assert.throws(() => checkedAction(action({...art,art_image:"../hidden.png"})),{code:"E_ARGUMENT"});
    assert.throws(() => checkedLibrary({ category: "unsupported" }), { code: "E_ARGUMENT" });
    assert.throws(() => checkedAction(action({ op: "asset_studio", action: "activate", asset: "", version: "" })),
        { code: "E_ARGUMENT" });
    const preview = (options: unknown) => action({ op: "asset_studio", action: "preview", options });
    for (const options of [
        { yaw: 360, pitch: -90, light: -360, pan: [-2, 2], zoom: .2, exposure: 0 },
        { yaw: -360, pitch: 90, light: 360, pan: [2, -2], zoom: 8, exposure: 3 },
    ]) assert.deepEqual(checkedAction(preview(options)), preview(options));
    for (const options of [
        { yaw: 361 }, { pitch: -90.1 }, { light: -361 }, { zoom: .19 }, { exposure: 3.01 },
        { pan: [2.1, 0] }, { pan: [0, -2.1] }, { pan: [0] }, { yaw: NaN }, { light: Infinity },
    ]) assert.throws(() => checkedAction(preview(options)), { code: "E_ARGUMENT" });
});

test("the command allowlist covers authoring, selection, viewport, modules and session controls", () => {
    const valid = [
        { op: "scene", field: "create", value: [1, 2, 3] }, { op: "scene", entity, field: "duplicate" },
        scene("translation", [1.5, 0, -2]), scene("rotation", [0, 0, 0, 1]), scene("scale", [1, 1, 1]),
        scene("color", [1, 0, 0.2, 1]), scene("parent", other), scene("parent", null),
        scene("name", "상자🎮".repeat(26)), scene("delete", true),
        { op: "select", entity: other }, { op: "select", entity: null }, { op: "focus", entity },
        { op: "panel", panel: "inspector", visible: false }, { op: "tool", tool: "rotate" },
        { op: "grid", enabled: true }, { op: "snap", enabled: false },
        { op: "profile", damage: 1 }, { op: "profile", preset: "action.top_down.pbr" },
        { op: "profile", damage: 10000, preset: "action.first_person.toon" },
        { op: "camera", value: { target: [0, 1, 2] } }, { op: "camera", value: { pitch_deg: -20, distance_m: 5 } },
        ...["undo", "redo", "save", "play", "stop", "pause", "resume", "step", "refresh", "build", "reset_view"]
            .map(op => ({ op })),
    ];
    for (const command of valid) {
        assert.deepEqual(checkedAction(action(command)), action(command));
    }
});

test("bad guards, paths, scripts, malformed and extra fields never form a native action", () => {
    const valid = action({ op: "save" });
    for (const input of [
        {}, { ...valid, id: 42 }, { ...valid, expected_revision: -1 }, { ...valid, expected_revision: Number.MAX_VALUE },
        { ...valid, expected_context: "" }, { ...valid, expected_context: "with spaces" }, { ...valid, expected_context: 1 },
    ]) assert.throws(() => checkedAction(input), { code: "E_ARGUMENT" });
    const invalid = [
        { op: "shell", command: "whoami" }, { op: "save", path: "outside" }, { op: "answer", text: "no" },
        { op: "scene", field: "create", value: [1, 2] }, scene("create", [1, 2, 3]),
        scene("duplicate", 1), scene("delete", false), scene("parent", entity), scene("parent", "junk"),
        scene("scale", [0, 1, 2]), scene("rotation", [0, 0, 0, 0]), scene("translation", [1, NaN, 0]),
        scene("color", [1, 2, 0, 1]), scene("color", [0, 1, 1]),
        scene("name", "\udfff"), scene("name", "a\nb"), scene("name", "🎮".repeat(81)), scene("name", "   "),
        { op: "panel", panel: "files", visible: true }, { op: "tool", tool: "execute" },
        { op: "profile" }, { op: "profile", preset: "other" }, { op: "profile", damage: 1.2 },
        { op: "profile", damage: 0 }, { op: "profile", damage: 10001 }, { op: "select", entity: 123 },
        { op: "camera", value: { pitch_deg: -91 } }, { op: "camera", value: { distance_m: 2001 } },
        { op: "camera", value: {} }, { op: "camera", value: { distance_m: 0 } },
        { op: "camera", value: { yaw_deg: Infinity } }, { op: "camera", value: { target: [0, 1] } },
        JSON.parse('{"op":"save","__proto__":{"enabled":true}}'),
    ];
    for (const command of invalid) {
        assert.throws(() => checkedAction(action(command)), { code: "E_ARGUMENT" }, JSON.stringify(command));
    }
});

test("AI can reimport an observed asset key and use prefab commands on the current entity only", () => {
    const key = "c".repeat(64);
    const editor = { ...state, assets: [{ asset_id: other, key }] };
    const command = { op: "asset_reimport", asset_id: other, expected_key: key };
    assert.deepEqual(checkedProposal({ command }, editor), command);
    assert.throws(() => checkedProposal({ command }, state), { code: "E_SELECTION" });
    assert.throws(() => checkedProposal({ command: { ...command, expected_key: "d".repeat(64) } }, editor),
        { code: "E_SELECTION" });
    assert.throws(() => checkedAction(action({ ...command, source: "other.gltf" })), { code: "E_ARGUMENT" });
    for (const name of ["create", "instantiate", "reapply", "revert", "detach"]) {
        const prefab = { op: "prefab", action: name, entity };
        assert.deepEqual(checkedProposal({ command: prefab }, editor), prefab);
        assert.throws(() => checkedProposal({ command: { ...prefab, entity: other } }, editor), { code: "E_SELECTION" });
        assert.throws(() => checkedAction(action({ ...prefab, value: {} })), { code: "E_ARGUMENT" });
    }
});

test("a script command accepts only a bounded strict module or explicit reset with a known hash", () => {
    const command = { op: "script", expected_sha256: "a".repeat(64), source: "--!strict\nreturn {}" };
    assert.deepEqual(checkedAction(action(command)), action(command));
    checkedAction(action({ ...command, source: null }));
    for (const change of [
        { source: "" }, { source: "--!strict\n--!nocheck\nreturn {}" }, { expected_sha256: "" },
        { source: "--!strict\n" + "가".repeat(3000) }, { source: "--!strict\n\0" }, { file: "other.luau" },
    ]) assert.throws(() => checkedAction(action({ ...command, ...change })), { code: "E_ARGUMENT" });
});

test("native settings accept bounded scalars and UTF-8 source while export is an explicit local action only", () => {
    const setting = {op:"game_setting",key:"score_rule",value:"return 2\n"};
    for (const value of [true, false, -1e9, 1e9, 4.35, setting.value, "한".repeat(2730)+"ab"]) {
        const input = action({...setting,value});
        assert.deepEqual(checkedAction(input),input);
    }
    for (const value of [null, [], {}, Infinity, NaN, 1e9+1, "", "\0", "\ud800", "한".repeat(2731)])
        assert.throws(() => checkedAction(action({...setting,value})),{code:"E_ARGUMENT"});
    for (const key of ["", "_field", "x.y", "../x", "a".repeat(65)])
        assert.throws(() => checkedAction(action({...setting,key})),{code:"E_ARGUMENT"});
    const local = action({op:"export_game"});
    assert.deepEqual(checkedCliAction(local),local);
    assert.throws(() => checkedAction(local),{code:"E_ARGUMENT"});
    for (const input of [{command:local.command},action({op:"export_game",path:"path"}),
        action({op:"trust_native"}),action({...setting,file:"source.luau"})])
        assert.throws(() => checkedCliAction(input),{code:"E_ARGUMENT"});
});

test("Codex sees only complete, closed object variants with distinct discriminators", () => {
    const visit = (node: any) => {
        if (!node || typeof node !== "object") return;
        if (node.type === "object") {
            assert.deepEqual(node.required, Object.keys(node.properties));
            assert.equal(node.additionalProperties, false);
        }
        Object.values(node).forEach(visit);
    };
    for (const raw of [proposalSchema, scriptProposalSchema, gameProposalSchema]) {
        const schema = JSON.parse(JSON.stringify(raw));
        visit(schema);
        const firstKeys = new Set<string>();
        for (const variant of schema.properties.command.anyOf) {
            const key = variant.required[0];
            for (const value of variant.properties[key].enum) {
                assert(!firstKeys.has(key + value));
                firstKeys.add(key + value);
            }
        }
        assert.equal(firstKeys.has("opscript"), raw === scriptProposalSchema);
        assert.equal(firstKeys.has("opgame_setting"), raw === gameProposalSchema);
        assert(!firstKeys.has("opexport_game"));
        if (raw === gameProposalSchema)
            for (const id of ["opcompose","opprofile","opgameplay","opquick_load","opbuild","fieldloadout"])
                assert(!firstKeys.has(id));
    }
});

test("AI actions only edit the selection, target existing IDs and discard unused profile fields", () => {
    const command = scene("name", "경사로");
    assert.deepEqual(checkedProposal({ command }, state), command);
    assert.throws(() => checkedProposal({ command }, { ...state, selected: null }), { code: "E_SELECTION" });
    assert.throws(() => checkedProposal({ command: { ...command, entity: other } }, state), { code: "E_SELECTION" });
    const missing = "00000000-0000-0000-0000-000000000112";
    assert.throws(() => checkedProposal({ command: scene("parent", missing) }, state), { code: "E_SELECTION" });
    assert.throws(() => checkedProposal({ command: { op: "focus", entity: missing } }, state), { code: "E_SELECTION" });
    const profile = { op: "profile", damage: 90, preset: null };
    assert.deepEqual(checkedProposal({ command: profile }, state), { op: "profile", damage: 90 });
    assert.throws(() => checkedProposal({ command: { ...profile, damage: null } }, state), { code: "E_ARGUMENT" });
    assert.deepEqual(checkedProposal({ command: { op: "select", entity: other } }, state), { op: "select", entity: other });
});
