import { isDeepStrictEqual as equal } from "node:util";
import { AgentError, hashString, object, revision, type Profile, type RecordValue, type Reply } from "./protocol.ts";
import { parseAction, type ActionContext } from "./provider.ts";

type Bindings = Record<string, string>;
export type Selection = { preset: string; damage: number; bindings: Bindings };
const supported = /^action\.(first_person|third_person|top_down)\.(pbr|toon)$/;
const changeableSlots = new Set(["camera.primary", "control.player", "aim.player", "render.style"]);

export function isAction(id: string): boolean {
    return supported.test(id);
}

function readBindings(preset: string, bindings: unknown): Bindings {
    const [, camera, style] = preset.split(".");
    if (!object(bindings) || bindings["camera.primary"] !== "maha.camera." + camera
        || bindings["render.style"] !== "maha.render." + style
        || !Object.values(bindings).every(id => typeof id === "string" && /^[a-z][a-z0-9_.]{1,127}$/.test(id))) {
        throw new AgentError("E_PROTOCOL", "Invalid action preset bindings");
    }
    return bindings as Bindings;
}

export function inspectAction(reply: Reply, original: Profile, validated: Reply) {
    const { preset, bindings, settings, parameters, lock, presets } = reply.result;
    if (reply.project_revision !== validated.project_revision || reply.result.revision !== reply.project_revision
        || preset !== original.preset.id || !equal(settings, original.settings) || !equal(bindings, original.bindings)
        || !object(lock) || lock.project_profile !== preset || !hashString(lock.input_sha256)
        || lock.input_sha256 !== validated.result.input_sha256) {
        throw new AgentError("E_STALE_REVISION", "Action project changed during inspection");
    }
    const damage = object(parameters) && parameters.damage;
    if (!object(damage) || !Array.isArray(presets) || !object(original.settings.combat)
        || !revision(damage.min) || !revision(damage.max) || damage.min < 1 || damage.max < damage.min
        || !revision(damage.default) || damage.default < damage.min || damage.default > damage.max
        || !revision(damage.value) || damage.value < damage.min || damage.value > damage.max) {
        throw new AgentError("E_PROTOCOL", "Missing or invalid arena parameters");
    }
    const { min, max, value } = damage;
    const rules = original.settings.combat.rules;
    const authored = object(rules) ? rules.damage : undefined;
    if ((authored ?? damage.default) !== value) {
        throw new AgentError("E_STALE_REVISION", "Inspected melee damage differs from the authored value");
    }
    const available = new Map<string, Bindings>();
    for (const item of presets) {
        if (object(item) && typeof item.id === "string" && isAction(item.id)) {
            available.set(item.id, readBindings(item.id, item.bindings));
        }
    }
    if (!available.has(preset)) throw new AgentError("E_UNSUPPORTED", "Current action preset is unavailable");
    const context: ActionContext = {
        preset, presets: [...available.keys()], damage: { min, max, default: damage.default, value },
    };
    const current: Selection = { preset, damage: value, bindings: readBindings(preset, bindings) };
    return { context, current, available };
}

export function selectAction(inspection: ReturnType<typeof inspectAction>, proposal: unknown) {
    const { context, current, available } = inspection;
    const change = parseAction(proposal, context);
    if (change.operation === "reject") {
        throw new AgentError("E_UNSUPPORTED", "Specify a supported action camera, render style or shared damage");
    }
    const preset = change.preset ?? current.preset;
    const damage = change.damage ?? current.damage;
    const args: string[] = [];
    if (preset !== current.preset) args.push("--preset", preset);
    if (damage !== current.damage) args.push("--set", "combat.rules.damage=" + damage);
    if (!args.length) throw new AgentError("E_UNCHANGED", "Action profile already matches the proposal");
    return { args, target: { preset, damage, bindings: preset === current.preset ? current.bindings : available.get(preset)! } };
}

function unchangedRoots(modules: unknown, changed: string[]) {
    if (!Array.isArray(modules)) throw new AgentError("E_PROTOCOL", "Missing action module selection");
    const roots = new Map<string, unknown>();
    for (const entry of modules) {
        if (!object(entry) || typeof entry.id !== "string") throw new AgentError("E_PROTOCOL", "Invalid action module");
        if (!changed.includes(entry.id)) roots.set(entry.id, entry);
    }
    return roots;
}

export function checkActionPlan(plan: RecordValue, original: Profile, before: Selection, target: Selection) {
    const settings = structuredClone(original.settings);
    if (before.damage !== target.damage && object(settings.combat)) {
        const rules = settings.combat.rules;
        settings.combat.rules = { ...(object(rules) ? rules : {}), damage: target.damage };
    }
    const changes = [...new Set([...Object.keys(before.bindings), ...Object.keys(target.bindings)])].sort()
        .filter(slot => before.bindings[slot] !== target.bindings[slot])
        .map(slot => ({ slot, from: before.bindings[slot], to: target.bindings[slot] }));
    const { candidate, added_modules, removed_modules, binding_changes } = plan;
    // Only the providers in the selected camera/control/aim/style bundle may enter or leave the graph.
    if (!object(candidate) || !object(candidate.preset) || plan.base_profile !== before.preset
        || plan.target_profile !== target.preset || candidate.preset.id !== target.preset
        || !equal(candidate, { ...original, preset: candidate.preset, modules: candidate.modules,
            bindings: target.bindings, settings })
        || !equal(binding_changes, changes) || changes.some(change => !changeableSlots.has(change.slot))
        || !equal(unchangedRoots(original.modules, changes.map(c => c.from)),
            unchangedRoots(candidate.modules, changes.map(c => c.to)))
        || !Array.isArray(added_modules) || !added_modules.every(id => changes.some(c => c.to === id))
        || !Array.isArray(removed_modules) || !removed_modules.every(id => changes.some(c => c.from === id))) {
        throw new AgentError("E_PERMISSION", "Plan exceeds the requested action profile change");
    }
    return {
        preset: { before: before.preset, after: target.preset }, damage: { before: before.damage, after: target.damage },
        binding_changes: changes, added_modules, removed_modules,
    };
}

export function actionEvidence(player: unknown, expected: Selection, expectedRevision: number,
    software: boolean, build?: unknown) {
    if (!object(player)) throw new AgentError("E_PROTOCOL", "Action Player response is missing");
    const { build_id, engine_build_id, built_lock_sha256, lock_sha256, ticks, run_log, camera, render_style, arena, gpu } = player;
    if (player.revision !== expectedRevision || typeof build_id !== "string" || !build_id
        || !hashString(engine_build_id) || !hashString(built_lock_sha256) || !hashString(lock_sha256)
        || ticks !== 2 || player.capture_tick !== ticks || !object(player.render_snapshot)
        || player.render_snapshot.project_revision !== expectedRevision || player.render_snapshot.tick !== ticks
        || typeof run_log !== "string" || !run_log || !object(camera) || !object(render_style)
        || camera.provider !== expected.bindings["camera.primary"] || render_style.provider !== expected.bindings["render.style"]
        || !object(arena) || !object(arena.current) || !object(arena.current.combat)
        || arena.current.combat.damage !== expected.damage || !object(gpu) || gpu.errors !== 0
        || gpu.software_adapter !== software || gpu.submitted_frames !== ticks
        || !object(gpu.shared_scene) || gpu.shared_scene.frames !== ticks
        || (build !== undefined && (!object(build) || build.revision !== expectedRevision || build.build_id !== build_id
            || build.engine_build_id !== engine_build_id || build.built_lock_sha256 !== built_lock_sha256
            || build.lock_sha256 !== lock_sha256))) {
        throw new AgentError("E_CANDIDATE", "Action Player does not match the requested settings and build");
    }
    return { preset: expected.preset, revision: expectedRevision, damage: expected.damage,
        camera: camera.provider, style: render_style.provider, ticks, run_log, software_dx12: software,
        build_id, engine_build_id, built_lock_sha256, lock_sha256 };
}
