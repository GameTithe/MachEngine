import { AgentError, hashString, object, revision, type RecordValue } from "../agent/protocol.ts";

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
const panel = literals("hierarchy", "inspector", "assets", "console", "history", "modules", "assistant", "scene", "script", "vfx");
const commands = [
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
    shape({ op: literals("undo", "redo", "save", "quick_save", "quick_load", "play", "stop", "pause", "resume", "step", "build", "refresh", "reset_view") }),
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

const action = shape({
    expected_revision: { schema: { type: "integer", minimum: 0 }, accepts: revision },
    expected_context: context, command: oneOf(...commands, camera(true),
        shape({ op: script, expected_sha256: digest, source }),
        shape({ op: profile, damage }), shape({ op: profile, preset }), shape({ op: profile, preset, damage })),
});
export const actionSchema = action.schema;

export type Guard = { expected_revision: number; expected_context: string };
export type Action = Guard & { command: RecordValue };

export function checkedAction(value: unknown): Action {
    if (!action.accepts(value)) throw new AgentError("E_ARGUMENT", "Expected a guarded MachStudio editor command");
    const { command } = value as Action;
    if (command.op === "scene" && (
        (command.field === "parent" && command.entity === command.value)
        || (command.field === "rotation" && (command.value as number[]).every(n => n === 0))
    )) throw new AgentError("E_ARGUMENT", "Invalid parent or orientation");
    return value as Action;
}

export function guard(state: RecordValue): Guard {
    if (!revision(state.revision) || !context.accepts(state.context)) {
        throw new AgentError("E_PROTOCOL", "MachStudio did not supply a revision and editor context");
    }
    return { expected_revision: state.revision, expected_context: state.context as string };
}

// Codex requires every property of a structured object to be present.
const choices = [...commands, camera(false), shape({ op: profile, damage: nullable(damage), preset: nullable(preset) }),
    shape({ op: literals("answer"), text: text(512) }), shape({ op: literals("reject") })];
const proposal = shape({ command: oneOf(...choices) });
const proposalWithScript = shape({ command: oneOf(...choices, shape({ op: script, source })) });
export const proposalSchema = proposal.schema;
export const scriptProposalSchema = proposalWithScript.schema;

export function checkedProposal(value: unknown, state: RecordValue, allowScript = false): RecordValue {
    const format = allowScript ? proposalWithScript : proposal;
    if (!format.accepts(value)) throw new AgentError("E_PROTOCOL", "Invalid editor proposal");
    const command = { ...(value as { command: RecordValue }).command };
    if (command.op === "quick_save" || command.op === "quick_load") {
        const runtime = state.runtime;
        if ((state.mode !== "playing" && state.mode !== "paused") || state.busy !== false
            || !object(runtime) || !revision(runtime.tick) || runtime.tick === 0
            || !object(runtime.save) || runtime.save.busy !== false) {
            throw new AgentError("E_UNSUPPORTED", "Quick save and load require a running or paused game with an idle slot");
        }
    }
    if (command.op === "script") {
        const script = state.script;
        if (!object(script) || script.id !== "melee_rules" || !hashString(script.sha256)
            || typeof state.script_draft === "string" || state.mode !== "stopped"
            || state.dirty !== false || state.busy !== false) {
            throw new AgentError("E_UNSUPPORTED", "Stop play and save the draft before changing a combat rule");
        }
        if (command.source === script.source || (command.source === null && script.origin === "module")) {
            throw new AgentError("E_UNSUPPORTED", "The proposed combat rule is unchanged");
        }
        command.expected_sha256 = script.sha256;
    }
    if (command.op === "profile") {
        if (command.damage === null) delete command.damage;
        if (command.preset === null) delete command.preset;
    }
    if (command.op === "answer" || command.op === "reject") return command;
    checkedAction({ ...guard(state), command });
    if ((command.op === "prefab" || (command.op === "scene" && command.field !== "create"))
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
    return command;
}
