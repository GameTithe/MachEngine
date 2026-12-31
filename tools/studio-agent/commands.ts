import { randomUUID } from "node:crypto";
import { AgentError, hashString, object, revision, type RecordValue } from "../agent/protocol.ts";
import { omitDuplicateReflections, validateCreation } from "./creation.ts";
import { checkedGameValue, gameKey, gameSource, nativeGame } from "./game.ts";

// Keep tool discovery, Codex structured output and the runtime allowlist in sync.
type Field = { schema: RecordValue; accepts: (input: unknown) => boolean };

function shape(fields: Record<string, Field>, allowSubset = false): Field {
    const names = Object.keys(fields);
    return {
        schema: {
            type: "object", additionalProperties: false,
            properties: Object.fromEntries(names.map(name => [name, fields[name].schema])),
            ...(allowSubset ? { minProperties: 1 } : { required: names }),
        },
        accepts(value) {
            if (!object(value)) return false;
            const keys = Object.keys(value);
            return (allowSubset ? keys.length > 0 : keys.length === names.length)
                && keys.every(key => Object.hasOwn(fields, key) && fields[key].accepts(value[key]));
        },
    };
}

function oneOf(...choices: Field[]): Field {
    return { schema: { anyOf: choices.map(field => field.schema) }, accepts: value => choices.some(f => f.accepts(value)) };
}

function literals(...values: string[]): Field {
    return { schema: { type: "string", enum: values }, accepts: value => typeof value === "string" && values.includes(value) };
}

function text(max: number): Field {
    return {
        schema: { type: "string", minLength: 1, maxLength: max },
        accepts: value => typeof value === "string" && value.trim().length > 0 && value.isWellFormed()
            && [...value].length <= max && !/[\u0000-\u001f]/.test(value),
    };
}

const flag: Field = { schema: { type: "boolean" }, accepts: value => typeof value === "boolean" };
const number: Field = { schema: { type: "number" }, accepts: Number.isFinite };
const positive: Field = {
    schema: { type: "number", exclusiveMinimum: 0 },
    accepts: value => typeof value === "number" && Number.isFinite(value) && value > 0,
};
function range(minimum: number, maximum: number): Field {
    return {
        schema: { type: "number", minimum, maximum },
        accepts: value => typeof value === "number" && value >= minimum && value <= maximum,
    };
}
const damage: Field = {
    schema: { type: "integer", minimum: 1, maximum: 10_000 },
    accepts: value => revision(value) && value >= 1 && value <= 10_000,
};
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const entity: Field = {
    schema: { type: "string", pattern: uuid.source },
    accepts: value => typeof value === "string" && uuid.test(value),
};
function nullable(field: Field): Field {
    const { schema } = field;
    return {
        schema: { ...schema, type: [schema.type, "null"],
            ...(Array.isArray(schema.enum) ? { enum: [...schema.enum, null] } : {}) },
        accepts: value => value === null || field.accepts(value),
    };
}
const nullableId = nullable(entity);

function vector(length: number, item = number): Field {
    return {
        schema: { type: "array", items: item.schema, minItems: length, maxItems: length },
        accepts: value => Array.isArray(value) && value.length === length && value.every(item.accepts),
    };
}

const preset = literals(...["first_person", "third_person", "top_down"]
    .flatMap(camera => ["pbr", "toon"].map(style => "action." + camera + "." + style)));
const digest: Field = { schema: { type: "string", pattern: "^[a-f0-9]{64}$" }, accepts: hashString };
const script = literals("script");
const source = nullable({
    schema: { type: "string", minLength: 10, maxLength: 8192 },
    accepts: value => typeof value === "string" && value.isWellFormed() && Buffer.byteLength(value) <= 8192
        && /^--!strict\r?\n/.test(value) && !/--!(nocheck|nonstrict)|[\u0000-\u0008\u000b\u000c\u000e-\u001f]/.test(value),
});
const scene = literals("scene");
const profile = literals("profile");
const panel = literals("hierarchy", "inspector", "assets", "console", "history", "modules", "assistant", "scene", "script", "character", "vfx", "wiki");
const assetStudio = literals("asset_studio");
const assetTab = literals("library", "generate", "queue", "styles");
const assetMode = literals("lit", "wireframe", "normal", "texture", "uv", "skeleton");
const assetView = literals("front", "back", "left", "right", "top", "bottom", "reset");
const slots = { model: nullableId, weapon: nullableId };
const gameplay = { op: literals("gameplay"), source, loadout: nullable(shape({ entity, ...slots })) };
const editorCommands = [
    shape({ action: literals("navigate"), op: assetStudio, tab: assetTab }),
    shape({ action: literals("preview"), op: assetStudio, options: oneOf(shape({ mode: assetMode }), shape({ view: assetView })) }),
    shape({ field: literals("create_asset"), op: scene, value: shape({asset_id: entity, translation: vector(3)}) }),
    shape({ field: literals("create"), op: scene, value: vector(3) }),
    shape({ field: literals("duplicate"), op: scene, entity }),
    shape({ field: literals("delete"), op: scene, entity, value: {
        schema: { type: "boolean", enum: [true] }, accepts: value => value === true,
    } }),
    shape({ field: literals("name"), op: scene, entity, value: text(80) }),
    shape({ field: literals("translation"), op: scene, entity, value: vector(3) }),
    shape({ field: literals("scale"), op: scene, entity, value: vector(3, positive) }),
    shape({ field: literals("rotation"), op: scene, entity, value: vector(4) }),
    shape({ field: literals("color"), op: scene, entity, value: vector(4, range(0, 1)) }),
    shape({ field: literals("parent"), op: scene, entity, value: nullableId }),
    shape({ op: literals("select"), entity: nullableId }),
    shape({ op: literals("focus"), entity }),
    shape({ op: literals("prefab"), action: literals("create", "instantiate", "reapply", "revert", "detach"), entity }),
    shape({ op: literals("asset_reimport"), asset_id: entity, expected_key: digest }),
    shape({ op: literals("panel"), panel, visible: flag }),
    shape({ op: literals("tool"), tool: literals("select", "move", "rotate", "scale") }),
    shape({ op: literals("grid", "snap"), enabled: flag }),
    shape({ op: literals("undo", "redo", "save", "play", "stop", "pause", "resume", "step", "refresh", "reset_view") }),
];
const commands = [
    ...editorCommands,
    shape({ field: literals("loadout"), op: scene, entity, value: shape(slots) }),
    shape({ op: literals("quick_save", "quick_load", "build") }),
];

const camera = (partial: boolean) => shape({
    op: literals("camera"),
    value: shape({
        target: vector(3, range(-1e7, 1e7)), yaw_deg: number, pitch_deg: range(-90, 90), distance_m: range(0.12, 2000),
    }, partial),
});
const context: Field = {
    schema: { type: "string", pattern: "^[!-~]{1,256}$" },
    accepts: value => typeof value === "string" && /^[!-~]{1,256}$/.test(value),
};

// Only direct, guarded MCP/CLI requests can submit reference files to the asset studio.
function options(required: Record<string, Field>, extra: Record<string, Field>): Field {
    const all = { ...required, ...extra };
    const schema = shape(all).schema;
    const keys = Object.keys(required);
    return {
        schema: { ...schema, required: keys },
        accepts: value => object(value) && keys.every(k => Object.hasOwn(value, k))
            && Object.entries(value).every(([k, v]) => Object.hasOwn(all, k) && all[k].accepts(v)),
    };
}
function arrayOf(item: Field, minItems: number, maxItems: number): Field {
    return {
        schema: { type: "array", minItems, maxItems, items: item.schema },
        accepts: value => Array.isArray(value) && value.length >= minItems && value.length <= maxItems
            && value.every(item.accepts),
    };
}
function integer(minimum: number, maximum: number): Field {
    return { schema: { type: "integer", minimum, maximum },
        accepts: v => revision(v) && v >= minimum && v <= maximum };
}
const assetId: Field = { schema: { type: "string", pattern: "^[0-9a-f]{32}$" },
    accepts: v => typeof v === "string" && /^[0-9a-f]{32}$/.test(v) };
const category = literals("character", "creature", "prop", "vehicle", "weapon", "environment");
const image: Field = {
    schema: { ...text(2048).schema, description: "Project-relative PNG, JPEG or WebP file using forward slashes." },
    accepts: v => typeof v === "string" && text(2048).accepts(v) && !v.startsWith("/")
        && !/[\\:]/.test(v) && !v.split("/").includes("..") && /\.(png|jpe?g|webp)$/i.test(v),
};
const style = options({ id: text(64) }, {
    name: text(160), version: integer(1, 1e9), art: text(160), proportions: text(160), material: text(160),
    palette: text(160), detail: text(160), description: text(1600), images: arrayOf(image,0,3),
});
const item = options({ category }, {
    prompt: text(4000), image, count: integer(1,99), name: text(120), asset: assetId, version: assetId,
    style_id: text(64), variation: flag, visual: flag, repair: flag,
});
const clearable = (field: Field) => oneOf(literals(""), field);
const filters = {
    category: clearable(category), search: clearable(text(1024)), folder: clearable(text(180)), favorites: flag,
};
const libraryQuery = options({}, {
    asset: assetId, job: assetId, ...filters,
    offset: integer(0,1e9), limit: integer(1,100),
});
export const librarySchema = libraryQuery.schema;
export function checkedLibrary(input: unknown): RecordValue {
    if (!libraryQuery.accepts(input)) throw new AgentError("E_ARGUMENT", "Invalid asset_library filters");
    return input as RecordValue;
}
const asset = (name: string, required: Record<string, Field> = {}, optional: Record<string, Field> = {}) =>
    options({ op: assetStudio, action: literals(name), ...required }, { revision: integer(0,1e9), ...optional });
const assetActions = [
    asset("sync"), asset("pause"), asset("run"),
    asset("navigate", {}, {tab: assetTab, asset: assetId, version: assetId,
        compare_version: assetId, art_image: clearable(image), detail: literals("model","art","compare","history","quality","info"),
        expanded: flag, ...filters, sort: literals("newest","name","score")}),
    asset("preview", {options: shape({mode: assetMode, view: assetView, zoom: range(.2,8), yaw: range(-360,360),
        pitch: range(-90,90), pan: vector(2,range(-2,2)), autorotate: flag, exposure: range(0,3),
        light: range(-360,360), fullscreen: flag,
        background: literals("dark","light","blue"), style: literals("toon","pbr")}, true)}),
    asset("edit", {asset: assetId}, {name: text(120), favorite: flag, folder: oneOf(literals(""),text(180)),
        tags: arrayOf(text(48),0,32)}),
    asset("enqueue", {items: arrayOf(item,1,100)}, {start: flag}),
    asset("remove", {job: assetId}), asset("retry", {job: assetId}, {start: flag}),
    asset("activate", {asset: assetId, version: assetId}),
    asset("validate", {asset: assetId, version: assetId}, {visual: flag, repair: flag}),
    asset("select_style", {style_id: text(64)}), asset("save_style", {style}, {duplicate: flag, activate: flag}),
    asset("preview_style", {prompt: text(4000), category}, {style}),
];
const colorHex: Field = {
    schema: { type: "string", pattern: "^#[0-9a-fA-F]{6}$" },
    accepts: value => typeof value === "string" && /^#[0-9a-fA-F]{6}$/.test(value),
};
const seed = integer(0, 2147483647);
const palette = { primary: colorHex, secondary: colorHex, accent: colorHex };
const part = shape({
    kind: literals("box","cylinder","sphere","cone","torus","crystal"), center: vector(3,range(-4,4)),
    size: vector(3,range(.01,4)), rotation: vector(3,range(-360,360)),
    material: literals("primary","secondary","accent","steel","dark"), mirror: flag,
});
const look = { prompt: text(1600), ...palette, size: range(.1, 8), detail: literals("simple", "ornate"), seed };
const noShape: Field = { schema: { type: "null" }, accepts: v => v === null };
const weaponTypes = literals("sword","axe","spear","staff","shield");
const mesh = (held: boolean) => [
    shape({ method: literals("blender"), category: held ? literals("weapon") : literals("weapon","prop","environment"),
        shape: held ? weaponTypes : literals("sword","axe","spear","staff","shield","chest","potion","crystal","pillar"), ...look }),
    shape({ method: literals("kit"), category: held ? literals("weapon") : literals("weapon","prop","vehicle","environment"),
        shape: noShape, ...look, parts: arrayOf(part,1,32) }),
    shape({ method: literals("pixal"), category: held ? literals("weapon") : category, shape: noShape, ...look }),
];
const keyframe = shape({
    clip: literals("attack","idle","walk","run","jump"), channel: literals("r_wrist","l_wrist","chest","head"),
    at: range(0,1), radius: range(.02,.5), offset: vector(3, range(-25,25)),
});
const motion = shape({
    style: literals("sword","punch"), weight: range(0,1), stride: range(.5,1.45), breath: range(0,1),
    reach: range(.35,.56), cadence: range(.7,1.4), idle_seconds: range(1,6), jump_height: range(.1,.7),
    edits: arrayOf(keyframe,0,16),
    take: nullable(shape({ sha256: digest, slot: literals("attack","idle","walk","run","jump") })),
});
const trigger = literals("slash","attack_started","hit","death","startup");
const effect = shape({
    style: literals("slash","burst","lightning","aura","fire","custom"), trigger, prompt: nullable(text(1600)),
    color: colorHex, accent: colorHex, duration: range(.15,3), intensity: range(.25,2), density: range(.25,2),
    scale: range(.1,5), loop: flag, seed, arc: nullable(range(65,220)), tilt: nullable(range(-60,60)),
    offset: nullable(vector(3,range(-1000,1000))),
});
const creation = {
    op: literals("compose"), entity, source,
    avatar: oneOf(nullableId, shape({ method: literals("atlas"), ...palette }),
        shape({ method: literals("pixal"), category: literals("character"), shape: noShape, ...look })),
    weapon: oneOf(nullableId, ...mesh(true)), motion: nullable(motion),
    props: arrayOf(shape({ model: oneOf(...mesh(false)), name: text(80), translation: vector(3,range(-10000,10000)), replace: nullableId }),0,4),
    effects: arrayOf(oneOf(effect, shape({ style: literals("remove"), trigger })),0,5),
};
const compose = shape({ ...creation, expected_sha256: digest, request_id: entity, allow_art: flag });
const guards = {
    expected_revision: { schema: { type: "integer", minimum: 0 }, accepts: revision }, expected_context: context,
};
const gameSetting = (value: Field) => shape({
    op: literals("game_setting"),
    key: { schema:{ type:"string", pattern:gameKey.source }, accepts:v => typeof v === "string" && gameKey.test(v) },
    value,
});
const gameNumber = range(-1e9, 1e9);
const gameCode: Field = { schema: { type:"string", minLength:1, maxLength:8192 }, accepts:gameSource };
const replaceMesh = shape({ field:literals("asset_id"), op:scene, entity, value:entity });
const localExport = shape({ ...guards, command:shape({ op:literals("export_game") }) });
export const composeSchema = shape({ ...guards, command: compose }).schema;
export const jobSchema = shape({ id: entity }).schema;
export function checkedJob(value: RecordValue): string {
    if (Object.keys(value).length !== 1 || !entity.accepts(value.id))
        throw new AgentError("E_ARGUMENT", "Expected a Studio job UUID");
    return value.id as string;
}
const action = shape({
    ...guards, command: oneOf(...commands, replaceMesh, gameSetting(oneOf(gameNumber, flag, gameCode)),
        ...assetActions, camera(true), compose, shape({ op: literals("cancel_job"), id: entity }),
        shape({ op: script, expected_sha256: digest, source }),
        shape({ ...gameplay, expected_sha256: digest }),
        shape({ op: profile, damage }), shape({ op: profile, preset }), shape({ op: profile, preset, damage })),
});
export const actionSchema = action.schema;

export type Guard = { expected_revision: number; expected_context: string };
export type Action = Guard & { command: RecordValue };

export function checkedAction(value: unknown): Action {
    if (!action.accepts(value)) throw new AgentError("E_ARGUMENT", "Expected a guarded MachStudio editor command");
    const { command } = value as Action;
    if (command.op === "compose") validateCreation(command);
    if (command.op === "scene" && (
        (command.field === "parent" && command.entity === command.value)
        || (command.field === "rotation" && (command.value as number[]).every(n => n === 0))
    )) throw new AgentError("E_ARGUMENT", "Invalid parent or orientation");
    return value as Action;
}

// Native export can execute a trusted project's build. Keep it out of MCP and Codex proposals.
export function checkedCliAction(value: unknown): Action {
    return localExport.accepts(value) ? value as Action : checkedAction(value);
}

export function guard(state: RecordValue): Guard {
    if (!revision(state.revision) || !context.accepts(state.context)) {
        throw new AgentError("E_PROTOCOL", "MachStudio did not supply a revision and editor context");
    }
    return { expected_revision: state.revision, expected_context: state.context as string };
}

// Codex requires every property of a structured object to be present.
const replies = [shape({ op: literals("answer"), text: text(512) }), shape({ op: literals("reject") })];
const choices = [...commands, camera(false), shape({ op: profile, damage: nullable(damage), preset: nullable(preset) }),
    ...replies];
const gameProposal = shape({ command: oneOf(...editorCommands, camera(false), replaceMesh,
    gameSetting(oneOf(gameNumber, flag, colorHex)), ...replies) });
const nativeEdits = new Set(["game_setting","scene","prefab","asset_reimport","save","play","undo","redo","refresh"]);
const proposal = shape({ command: oneOf(...choices) });
const proposalWithArt = shape({ command: oneOf(...choices, shape({ ...creation, source: noShape })) });
const proposalWithScript = shape({ command: oneOf(...choices, shape(gameplay), shape({ op: script, source }), shape(creation)) });
export const proposalSchema = proposal.schema;
export const artProposalSchema = proposalWithArt.schema;
export const scriptProposalSchema = proposalWithScript.schema;
export const gameProposalSchema = gameProposal.schema;

export function checkedProposal(value: unknown, state: RecordValue, allowScript = false, allowArtEdit = false): RecordValue {
    const game = nativeGame(state);
    const format = game ? gameProposal : allowScript ? proposalWithScript : allowArtEdit ? proposalWithArt : proposal;
    if (!format.accepts(value)) throw new AgentError("E_PROTOCOL", "Invalid editor proposal");
    const command = structuredClone((value as { command: RecordValue }).command);
    if (game) {
        if (nativeEdits.has(String(command.op))) {
            if (typeof state.script_draft === "string")
                throw new AgentError("E_UNSUPPORTED", "게임 코드 탭에서 편집 중인 코드를 먼저 적용하거나 되돌리세요.");
            if (state.mode !== "stopped" || state.busy !== false)
                throw new AgentError("E_UNSUPPORTED", "게임을 멈추고 진행 중인 작업을 마친 뒤 변경하세요.");
        }
        if (command.op === "game_setting") command.value = checkedGameValue(game, command.key, command.value);
        if (command.op === "scene" && command.field === "delete" &&
            Object.values(game.roles).some(role => role.required && role.entity === command.entity))
            throw new AgentError("E_UNSUPPORTED", "게임 실행에 필요한 오브젝트는 삭제할 수 없습니다.");
        const history = object(state.history) ? state.history : {};
        const savedHistory = (command.op === "undo" && Array.isArray(history.draft) && !history.draft.length)
            || (command.op === "redo" && history.draft_redo === 0);
        if (!game.trusted && (savedHistory || command.op === "play" || (command.op === "save" && state.dirty === true)))
            throw new AgentError("E_UNSUPPORTED", "에디터에서 이 프로젝트의 로컬 빌드와 실행을 먼저 허용하세요.");
    }
    if (command.op === "quick_save" || command.op === "quick_load") {
        const runtime = state.runtime;
        if ((state.mode !== "playing" && state.mode !== "paused") || state.busy !== false
            || !object(runtime) || !revision(runtime.tick) || runtime.tick === 0
            || !object(runtime.save) || runtime.save.busy !== false) {
            throw new AgentError("E_UNSUPPORTED", "Quick save and load require a running or paused game with an idle slot");
        }
    }
    const equip = command.op === "gameplay" ? command.loadout : command.field === "loadout" ? command.value : null;
    if (object(equip)) {
        const target = command.op === "gameplay" ? equip.entity : command.entity;
        const actors = object(state.scene) ? state.scene.entities : null;
        if ((object(state.settings) && object(state.settings.arena) && target === state.settings.arena.enemy) ||
            !Array.isArray(actors) || !actors.some(a => object(a) && a.id === target && object(a.components)
            && a.components.character_motor) || (!equip.model && !equip.weapon)) {
            throw new AgentError("E_UNSUPPORTED", "플레이어와 장착할 모델을 지정하세요.");
        }
        for (const id of [equip.model, equip.weapon]) {
            if (id && (!Array.isArray(state.assets) || !state.assets.some(a => object(a) && a.asset_id === id && !a.stale))) {
                throw new AgentError("E_UNSUPPORTED", "프로젝트에 등록된 3D 모델이 필요합니다. 원화는 장착할 수 없습니다.");
            }
        }
    }
    if (command.op === "script" || command.op === "gameplay" || command.op === "compose") {
        const script = state[command.op === "compose" ? "gameplay" : command.op];
        if (!object(script) || script.id !== (command.op === "script" ? "melee_rules" : "gameplay") || !hashString(script.sha256)
            || typeof state.script_draft === "string" || state.mode !== "stopped"
            || state.dirty !== false || state.busy !== false) {
            throw new AgentError("E_UNSUPPORTED", "플레이를 멈추고 장면과 Luau 초안을 먼저 저장하세요.");
        }
        if (command.op === "compose") {
            omitDuplicateReflections(command);
            command.request_id = randomUUID();
            command.allow_art = object(state.creation) && state.creation.allow_art === true;
            validateCreation(command, state);
        } else if (!equip && (command.source === script.source || (command.source === null && script.origin === "module"))) {
            throw new AgentError("E_UNSUPPORTED", "기존 Luau 코드와 같습니다.");
        }
        command.expected_sha256 = script.sha256;
    }
    if (command.op === "profile") {
        if (command.damage === null) delete command.damage;
        if (command.preset === null) delete command.preset;
    }
    if (command.op === "answer" || command.op === "reject") return command;
    checkedAction({ ...guard(state), command });
    if (command.op === "scene" && command.field === "create_asset" && (!Array.isArray(state.assets)
        || !state.assets.some(a => object(a) && object(command.value) && a.asset_id === command.value.asset_id && !a.stale))) {
        throw new AgentError("E_ARGUMENT", "Select a registered model in this project");
    }
    if ((command.op === "prefab" || (command.op === "scene" && !["create","create_asset","loadout"].includes(String(command.field))))
        && (!state.selected || command.entity !== state.selected)) {
        throw new AgentError("E_SELECTION", "Select the object to edit first");
    }
    if (command.op === "asset_reimport" && (!Array.isArray(state.assets) || !state.assets.some(item =>
        object(item) && item.asset_id === command.asset_id && item.key === command.expected_key))) {
        throw new AgentError("E_SELECTION", "Only a listed asset and its current key can be reimported");
    }
    const ids = [command.entity, command.field === "parent" ? command.value : null];
    const entities = object(state.scene) ? state.scene.entities : null;
    if (ids.some(id => id && (!Array.isArray(entities) || !entities.some(item => object(item) && item.id === id)))) {
        throw new AgentError("E_SELECTION", "Unknown scene entity");
    }
    if (command.op === "scene" && command.field === "asset_id") {
        const target = Array.isArray(entities) && entities.find(item => object(item) && item.id === command.entity);
        const mesh = object(target) && object(target.components) && target.components.mesh_renderer;
        if (!object(mesh) || !entity.accepts(mesh.asset_id))
            throw new AgentError("E_UNSUPPORTED", "교체할 모델이 있는 오브젝트를 선택하세요.");
        if (!Array.isArray(state.assets) || !state.assets.some(item =>
            object(item) && item.asset_id === command.value && item.stale === false))
            throw new AgentError("E_UNSUPPORTED", "이 프로젝트에 등록된 최신 모델을 선택하세요.");
    }
    return command;
}
