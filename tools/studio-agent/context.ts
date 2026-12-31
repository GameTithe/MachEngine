import { AgentError, object, type RecordValue } from "../agent/protocol.ts";
import { nativeGame } from "./game.ts";

function rows(value: unknown): RecordValue[] {
    return Array.isArray(value) ? value.filter(object) : [];
}

function pick(value: unknown, fields: string[]) {
    if (!object(value)) return {};
    return Object.fromEntries(fields.filter(key => Object.hasOwn(value, key)).map(key => [key, value[key]]));
}

function controls(value: unknown) {
    const enabled: string[] = [], disabled: string[] = [], active: string[] = [];
    for (const item of rows(value)) {
        if (typeof item.id !== "string" || item.visible === false) continue;
        // The checkbox authorizes extra provider usage only. Advertise the effective tools below.
        if (item.id === "assistant.allow_art") continue;
        if (item.focused || item.active) active.push(item.id);
        if (/^hierarchy\.[0-9a-f-]{36}$/.test(item.id)) continue;
        const id = item.id.replace(/^(transform\.\w+)\.[XYZ]$/, "$1");
        const list = item.enabled ? enabled : disabled;
        if (!list.includes(id)) list.push(id);
    }
    return { enabled, disabled, active };
}

function arenaContext(state: RecordValue, includeSource: boolean, includeArt: boolean) {
    const modules = object(state.modules) ? state.modules : {};
    return {
        ...pick(state, ["job", "preset", "parameters"]),
        modules: {
            ...pick(modules, ["bindings", "installed"]),
            roots: rows(modules.roots).map(root => root.id), presets: rows(modules.presets).map(preset => preset.id),
        },
        gameplay: includeSource ? pick(state.gameplay, ["id","origin","callback","types","max_bytes","source"]) : undefined,
        models: state.registered_models,
        creation: includeArt && object(state.creation) ? {
            ...pick(state.creation, ["recipes","takes"]),
            local_methods: ["blender","atlas","kit","motion","slash","burst","lightning","aura","fire"],
            additional_methods: state.creation.allow_art === true ? ["pixal","custom"] : [],
            max_props:4, max_effects:5,
        } : undefined,
        enemy: object(state.settings) ? pick(state.settings.arena, ["enemy"]).enemy : undefined,
        equipment: object(state.settings) ? pick(state.settings.character_presentation, ["loadout"]).loadout : undefined,
        script_tab: state.script_tab,
        script_draft: includeSource && typeof state.script_draft === "string" ? state.script_draft : undefined,
        script: includeSource ? pick(state.script, ["id", "origin", "callback", "types", "rules", "max_bytes", "source"])
            : pick(state.script, ["id", "origin", "callback"]),
    };
}

// The model needs scene identity and command values. MCP still returns the exact native snapshot.
export function modelContext(state: RecordValue, includeSource = false, includeArt = false, wiki?: RecordValue): RecordValue {
    if (!object(state.scene) || !Array.isArray(state.scene.entities)) {
        throw new AgentError("E_PROTOCOL", "Missing MachStudio scene");
    }
    const game = nativeGame(state);
    const entities = rows(state.scene.entities);
    const selection = entities.find(item => item.id === state.selected);
    const viewport = object(state.viewport) ? state.viewport : {};
    const projected = new Map(rows(viewport.items).map(item => [item.id, item]));
    const panels = object(state.panels) ? state.panels : {};
    const runtime = object(state.runtime) ? state.runtime : {};
    const history = object(state.history) ? state.history : {};
    const studio = object(state.asset_studio) ? state.asset_studio : {};
    const assetUI = object(studio.ui) ? studio.ui : {};
    const summary = entities.filter(item => item !== selection).map(item => {
        const parts = object(item.components) ? item.components : {};
        const mesh = object(parts.mesh_renderer) ? parts.mesh_renderer : {};
        const transform = object(parts.transform) ? parts.transform : {};
        return {
            id: item.id, name: item.name, parent: item.parent ?? undefined,
            mesh: mesh.asset_id, color: mesh.color, character_motor: game ? undefined : Boolean(parts.character_motor),
            local_translation: game ? transform.translation : undefined,
            position: projected.get(item.id)?.position, visible: projected.get(item.id)?.visible,
        };
    });
    const context = {
        wiki,
        selected: state.selected ?? null,
        selected_entity: selection ?? null,
        script_draft_changed: typeof state.script_draft === "string",
        ...pick(state, ["project", "revision", "edit_revision", "mode", "busy", "dirty",
            "tool", "grid", "snap", "camera"]),
        ...(game ? { native_game:game, job:pick(state.job, ["id", "op", "status", "stage", "cancellable"]) }
            : arenaContext(state, includeSource, includeArt)),
        controls: controls(state.controls),
        panels: Object.fromEntries(Object.entries(panels).map(([id, panel]) =>
            [id, pick(panel, ["label", "open", "visible", "focused"])])),
        viewport: {
            ...pick(viewport, ["editable", "hovered", "drag_axis", "preview"]),
            selected: pick(projected.get(state.selected), ["position", "visible", "pick_screen"]),
        },
        scene: { count: entities.length, other_entities: summary },
        assets: rows(state.assets).map(asset => pick(asset, ["asset_id", "key", "source", "stale", "reason", "style"])),
        asset_studio: {
            library: pick(studio.library, ["revision","running","paused","active_style","jobs","assets","pending"]),
            ui: {
                ...pick(assetUI, ["tab","detail","asset","version","displayed_art","compare_version","category","expanded"]),
                form: pick(assetUI.form, ["category","count","bulk","has_image","style_id","repair","visual"]),
            },
            preview: pick(studio.preview, ["mode","style","loaded","loading","triangles","joints","zoom","autorotate"]),
        },
        effects: rows(state.vfx).map(e => pick(e, ["id", "trigger", "enabled", "loop", "scale"])),
        history: {
            ...pick(history, ["can_undo", "can_redo", "draft_redo"]),
            draft: Array.isArray(history.draft) ? history.draft.slice(-3) : [],
            entries: rows(history.entries).slice(-3).map(item => pick(item, ["revision", "action", "profile"])),
        },
        runtime: {
            ...pick(runtime, ["mode", "paused", "tick", "phase", "player_hp", "enemy_hp", "damage",
                "cooldown_ticks", "player_position", "enemy_position", "error"]),
            save: game ? undefined : pick(runtime.save, ["phase", "busy", "format", "tick", "migrated", "backup", "error"]),
            reload: game ? undefined : pick(runtime.reload, ["phase", "tick", "revision", "error"]),
        },
        diagnostics: Array.isArray(state.diagnostics) ? state.diagnostics.slice(-3) : [],
    };
    if (Buffer.byteLength(JSON.stringify(context)) > 256 * 1024) {
        throw new AgentError("E_CONTEXT_LIMIT", "The editor state is too large for one assistant turn");
    }
    return context;
}
