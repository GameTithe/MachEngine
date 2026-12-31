import { AgentError, hashString, object, revision, type RecordValue } from "../../agent/protocol.ts";
import { evidenceFiles, expectEvidence, sha } from "./evidence-files.ts";
import { gameSchema } from "../game.ts";

export { describeChanges, systemNotes } from "./evidence-notes.ts";
export { audit, type AuditResult } from "./evidence-audit.ts";

type Scalar = string | number | boolean;
export type Evidence = {
    id: string; name: string; revision: number; fingerprint: string;
    projectHash: string; sceneHash?: string; lockHash?: string; action?: string;
    facts: Record<string, Scalar>;
    gameLabels?: Record<string, string>;
    resolved?: string[];
    disabled?: string[];
    modules: { id: string; version: string; direct: boolean }[];
    entities: {
        id: string; name: string; parent?: string; mesh?: string; position?: string; hash: string;
        rotation?: string; scale?: string; color?: string
    }[];
    assets: { id: string; source?: string; hash: string }[];
    effects: { id: string; trigger: string; enabled: boolean; loop: boolean; style?: string; color?: string; arc?: number }[];
};

const uuid = /^[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}$/i;
const moduleId = /^[a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*)+$/;
const dict = (x: unknown) => object(x) ? x : {};
const text = (v: unknown) => typeof v === "string" && v.length <= 256 ? v : undefined;

function rows(value: unknown, max: number) {
    if (value === undefined) return [];
    expectEvidence(Array.isArray(value) && value.length <= max && value.every(object), "저장된 목록의 형식이나 크기를 확인하세요.");
    return value as RecordValue[];
}

function selectModules(profile: RecordValue, lock?: RecordValue) {
    const roots = rows(profile.modules, 512);
    const direct = new Map(roots.map(row => [row.id, row.version]));
    if (lock) {
        expectEvidence(lock.project_profile === dict(profile.preset).id && lock.target === profile.target
            && Object.entries(dict(profile.bindings)).every(([slot, id]) => dict(dict(lock.bindings)[slot]).provider === id),
            "프로젝트의 모듈 연결과 잠금 파일이 다릅니다. 프로젝트에서 모듈을 다시 확인하세요.");
    }
    const list = (lock ? rows(lock.modules, 512) : roots).map(({ id, version }) => {
        expectEvidence(typeof id === "string" && id.length <= 128 && moduleId.test(id) &&
            typeof version === "string" && /^\d{1,6}\.\d{1,6}\.\d{1,6}$/.test(version), "모듈 이름이나 버전을 확인하세요.");
        return { id, version, direct: direct.has(id) };
    });
    const selected = new Map(list.map(item => [item.id, item.version]));
    expectEvidence(roots.length && direct.size === roots.length && selected.size === list.length &&
        roots.every(item => typeof item.id === "string" && selected.get(item.id) === item.version),
        "프로젝트가 지정한 모듈과 잠긴 버전이 맞지 않습니다.");
    return list;
}

function entitiesOf(scene?: RecordValue) {
    function vector(value: unknown, size: number) {
        return Array.isArray(value) && value.length === size && value.every(Number.isFinite)
            ? value.map(n => +n.toFixed(4)).join(", ") : undefined;
    }
    const entities = rows(scene?.entities, 16384).map(e => {
        const id = text(e.id);
        expectEvidence(id && uuid.test(id) && object(e.components), "장면의 객체 식별자나 구성 요소를 확인하세요.");
        const t = dict(e.components.transform), mesh = dict(e.components.mesh_renderer);
        return {
            id, name: text(e.name) ?? "", parent: text(e.parent), mesh: text(mesh.asset_id),
            position: vector(t.translation, 3), rotation: vector(t.rotation, 4), scale: vector(t.scale, 3),
            color: vector(mesh.color, 4), hash: sha(JSON.stringify(e))
        };
    });
    expectEvidence(new Set(entities.map(item => item.id)).size === entities.length, "장면에 중복된 객체 식별자가 있습니다.");
    return entities;
}

function summarize(profile: RecordValue, scene: RecordValue | undefined, pin: RecordValue | undefined,
    entities: Evidence["entities"], effects: Evidence["effects"], assets: Evidence["assets"]) {
    const settings = dict(profile.settings), combat = dict(settings.combat), animation = dict(combat.animation);
    const facts: Evidence["facts"] = {};
    function fact(key: string, v: unknown) {
        if (typeof v === "boolean" || (typeof v === "number" && Number.isFinite(v)) ||
            (typeof v === "string" && v.length <= 160)) facts[key] = v;
    }
    fact("preset.id", dict(profile.preset).id);
    fact("preset.version", dict(profile.preset).version);
    fact("target", profile.target);
    fact("engine.version", pin?.version);
    fact("engine.engine_api", pin?.engine_api);
    if (pin) for (const field of ["source_revision", "source_hash", "luau_revision", "toolchain_lock_hash"]) {
        const digest = pin[field];
        if (typeof digest === "string" && /^(?:[0-9a-f]{40}|[0-9a-f]{64})$/.test(digest)) fact("engine." + field, digest);
    }
    for (const [slot, id] of Object.entries(dict(profile.bindings))) {
        if (moduleId.test(slot) && typeof id === "string" && moduleId.test(id)) fact("bindings." + slot, id);
    }
    const native = Object.hasOwn(dict(settings.project_sections), "studio.game");
    if (!native) {
        for (const k of ["simulation_hz", "movement_speed"]) fact("settings." + k, settings[k]);
        for (const [k, v] of Object.entries(dict(settings.module_settings))) {
            // Free text from future modules may contain private configuration. Keep known choices and numeric switches.
            if (typeof v === "string" && k !== "movement_mode" && k !== "aim_mode") continue;
            if (/^[a-z][a-z0-9_]{0,63}$/.test(k)) fact("settings.module_settings." + k, v);
        }
        for (const k of ["damage", "windup_ticks", "active_ticks", "recovery_ticks", "immunity_ticks", "reach_m"])
            fact("settings.combat.rules." + k, dict(combat.rules)[k]);
    }
    for (const k of ["ambient", "shadow_strength", "softness", "face_fill", "light_lux", "exposure_ev"])
        fact("settings.toon." + k, dict(settings.toon)[k]);
    const parts = scene ? rows(scene.entities, 16384).map(e => dict(e.components)) : [];
    if (scene) {
        fact("scene.entities", entities.length);
        for (const k of ["character_motor", "mesh_renderer", "collider"]) fact("scene." + k, parts.filter(p => object(p[k])).length);
        const sources = Object.values(dict(dict(dict(settings.editor).prefabs).sources));
        fact("prefab.sources", sources.length);
        fact("prefab.instances", sources.reduce<number>((sum, s) => sum + Object.keys(dict(dict(s).instances)).length, 0));
    }
    if (scene && !native) {
        const enemy = text(dict(settings.arena).enemy);
        const loadout = dict(dict(settings.character_presentation).loadout);
        const players = entities.filter((e, i) => e.id !== enemy && object(parts[i].character_motor));
        const actor = players.find(e => e.id === loadout.actor) ?? (players.length === 1 ? players[0] : undefined);
        const weapon = actor && entities.find(e => e.id === loadout.weapon && e.parent === actor.id);
        const actors = rows(combat.actors, 256);
        for (const [role, entity] of [["player", actor], ["enemy", entities.find(e => e.id === enemy)]] as const) {
            if (!entity) continue;
            fact(role + ".id", entity.id);
            fact(role + ".model", entity.mesh);
            fact(role + ".health", actors.find(a => a.id === entity.id)?.health);
        }
        if (actor) fact("player.has_weapon", !!weapon?.mesh);
        fact("player.weapon", weapon?.mesh);
        const recipes = dict(dict(dict(settings.project_sections)["studio.creative"]).data);
        const rig = dict(dict(dict(recipes.rigs)[actor?.mesh ?? ""]).recipe);
        const avatar = rig.asset_id === actor?.mesh ? rig : dict(recipes.avatar);
        const item = dict(recipes.weapon);
        if (actor?.mesh && loadout.actor === actor.id && avatar.asset_id === actor.mesh) {
            const motion = dict(avatar.motion);
            fact("avatar.method", dict(avatar.model).method);
            fact("animation.style", motion.style);
            fact("animation.cadence", motion.cadence);
            fact("animation.take", dict(motion.take).slot);
        }
        if (weapon?.mesh && item.asset_id === weapon.mesh) {
            const design = dict(item.model);
            fact("weapon.shape", design.shape);
            fact("weapon.method", design.method);
            fact("weapon.size", design.size);
            fact("weapon.primary", design.primary);
        }
    }
    fact("assets.registered", assets.length);
    if (native) return facts;
    for (const key of ["gameplay", "script"]) {
        const source = combat[key];
        fact("combat." + key, typeof source === "string" && !!source);
        if (typeof source === "string" && source) fact("combat." + key + "_sha256", sha(source));
    }
    fact("animation.asset_id", animation.asset_id);
    fact("animation.attack_clip", animation.attack_clip);
    fact("animation.hand_joint", dict(animation.motion_set).hand_joint);
    fact("animation.motion_set", object(animation.motion_set));
    fact("effects.enabled", effects.filter(effect => effect.enabled).length);
    return facts;
}

function gameFacts(section: unknown, facts: Evidence["facts"], entities: Evidence["entities"]) {
    if (section === undefined) return;
    const schema = gameSchema(section);
    const values = dict(dict(dict(section).data).values);
    const display: Record<string,string> = {};
    facts["game.target"] = schema.target;
    for (const field of schema.fields) {
        const source = values[field.key];
        const label = field.group + " · " + field.label;
        if ("read_only" in field && typeof source === "string") {
            const key = "game.rules." + field.key + ".sha256";
            facts[key] = sha(source);
            display[key] = label + " 해시";
        } else if ("value" in field) {
            const key = "game.values." + field.key;
            facts[key] = field.value;
            display[key] = label;
        }
    }
    const present = new Set(entities.map(e => e.id));
    for (const [role,binding] of Object.entries(schema.roles)) {
        if (present.has(binding.entity)) facts["game.roles." + role] = binding.entity;
    }
    return display;
}

async function collect(root: string, parameters?: RecordValue): Promise<Evidence> {
    const files = await evidenceFiles(root);
    const { value: profile, hash: projectHash } = (await files.json("project.maha.json", 8 << 20))!;
    const id = text(profile.project_id), name = text(profile.name);
    expectEvidence(id && uuid.test(id) && name && profile.schema_version === 1 && object(profile.settings)
        && object(profile.preset) && typeof profile.preset.id === "string" && object(profile.bindings),
        "MachStudio 프로젝트의 ID와 형식을 확인하세요.");
    const journal = (await files.json(".maha/revision.json", 64 << 20, true))?.value;
    const rev = journal ? journal.revision : 0;
    expectEvidence(revision(rev), "프로젝트 저장 이력의 리비전을 확인하세요.");
    const last = Array.isArray(journal?.history) ? journal.history.at(-1) : undefined;
    const action = object(last) && last.project_sha256 === projectHash && last.revision === rev
        && typeof last.action === "string" && ["initial", "edit", "undo", "redo"].includes(last.action) ? last.action : undefined;
    const lock = await files.json("modules.lock.json", 2 << 20, true);
    const pin = await files.json("engine.maha.json", 64 << 10, true);
    const modules = selectModules(profile, lock?.value);
    const ref = profile.settings.scene_snapshot;
    let scene = await files.json("primitive.scene.json", 16 << 20, !profile.preset.id.startsWith("action."));
    if (ref !== undefined) {
        expectEvidence(scene && object(ref) && hashString(ref.sha256) && scene.hash === ref.source_sha256,
            "원본 장면과 편집본의 참조가 맞지 않습니다.");
        scene = await files.json("scenes/" + ref.sha256 + ".scene.json", 16 << 20);
        expectEvidence(scene?.hash === ref.sha256, "저장한 장면과 편집본의 해시가 다릅니다.");
    }
    expectEvidence(!scene || Array.isArray(scene.value.entities), "장면의 객체 목록을 확인하세요.");
    const entities = entitiesOf(scene?.value);
    const assets = (await files.records()).map(({ value, hash }) => {
        const source = text(value.source)?.replaceAll("\\", "/");
        return { id: String(value.asset_id), hash, source: source && !/(?:^\/|:|(?:^|\/)\.\.?(?:\/|$))/.test(source) ? source : undefined };
    });
    const creation = dict(dict(dict(profile.settings.project_sections)["studio.creative"]).data);
    const game = dict(profile.settings.project_sections)["studio.game"];
    const effects = rows(game === undefined ? dict(profile.settings.combat).effects : undefined, 256).map(effect => {
        const trigger = text(effect.trigger), id = text(effect.id);
        expectEvidence(trigger && id && typeof effect.enabled === "boolean", "전투 이펙트 연결을 확인하세요.");
        const recipe = dict(dict(creation.effects)[trigger.replace(/^player_/, "")]);
        return {
            id, trigger, enabled: effect.enabled, loop: effect.loop === true, style: text(recipe.style),
            color: text(recipe.color), arc: typeof recipe.arc === "number" && Number.isFinite(recipe.arc) ? recipe.arc : undefined
        };
    });
    const facts = summarize(profile, scene?.value, pin?.value, entities, effects, assets);
    const gameLabels = gameFacts(game, facts, entities);
    const resolved: string[] = [], disabled: string[] = [];
    // Defaults are intentionally absent from the file. Resolve from the same engine as the editor.
    for (const k of Object.keys(gameLabels ? {} : parameters ?? {}).sort()) {
        if (!/^[a-z][a-z0-9_]{0,63}$/.test(k)) continue;
        const value = parameters![k];
        const key = k === "damage" ? "settings.combat.rules.damage" :
            k === "movement_speed" ? "settings.movement_speed" : "settings.module_settings." + k;
        if (value === null) { disabled.push(key); continue; }
        if (Object.hasOwn(facts, key)) continue;
        if (typeof value === "boolean" || (typeof value === "number" && Number.isFinite(value)) ||
            (typeof value === "string" && (k === "movement_mode" || k === "aim_mode") && value.length <= 64)) {
            facts[key] = value;
            resolved.push(key);
        }
    }
    await files.finish();
    const fingerprint = sha(JSON.stringify([projectHash, scene?.hash, lock?.hash, pin?.hash, assets.map(a => a.hash),
        resolved.map(key => [key, facts[key]]), disabled]));
    return {
        id, name, revision: rev, fingerprint, projectHash, sceneHash: scene?.hash, lockHash: lock?.hash, action,
        facts, gameLabels, resolved, disabled, modules, entities, assets, effects
    };
}

export async function collectEvidence(projectRoot: string, parameters?: RecordValue): Promise<Evidence> {
    try { return await collect(projectRoot, parameters); }
    catch (error) {
        if (error instanceof AgentError) throw error;
        throw new AgentError("E_WIKI_EVIDENCE", "저장된 프로젝트를 읽지 못했습니다. 프로젝트 파일, 저장 상태와 접근 권한을 확인하세요.");
    }
}
