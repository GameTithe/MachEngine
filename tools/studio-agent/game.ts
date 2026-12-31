import { AgentError, object, type RecordValue } from "../agent/protocol.ts";

export const gameKey = /^[A-Za-z][A-Za-z0-9_]{0,63}$/;
const roleName = /^[A-Za-z][A-Za-z0-9_.]{0,63}$/;
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;

type Limits = { type: string; min?: number; max?: number; options?: string[] };
type GameField = { key: string; label: string; group: string } & (
    { type: "luau"; read_only: true } |
    (Limits & { value: number | boolean; default: number | boolean })
);
type Game = {
    target: string; trusted: boolean; positive_x_right?: boolean;
    fields: GameField[];
    roles: Record<string, { entity: string; required: boolean; ground?: { min_scale:number; max_scale:number } }>;
};

function invalid(): never {
    throw new AgentError("E_PROTOCOL", "게임 설정을 확인할 수 없습니다. 프로젝트를 다시 열어 주세요.");
}

function label(value: unknown): string {
    if (typeof value !== "string" || !value.length || !value.isWellFormed() ||
        Buffer.byteLength(value) > 128 || /[\u0000-\u001f]|##/.test(value)) invalid();
    return value;
}

function numeric(type: string, value: unknown): value is number {
    return typeof value === "number" && Number.isFinite(value) && Math.abs(value) <= 1e9 &&
        (type === "number" || Number.isInteger(value));
}

export function gameSource(value: unknown): value is string {
    return typeof value === "string" && value.length > 0 && value.isWellFormed() &&
        !value.includes("\0") && Buffer.byteLength(value) <= 8192;
}

function accepts(field: Limits, value: unknown): value is number | boolean {
    if (field.type === "boolean") return typeof value === "boolean";
    if (!numeric(field.type, value)) return false;
    switch (field.type) {
        case "integer": case "number":
            return field.min !== undefined && field.max !== undefined && field.min <= value && value <= field.max;
        case "color": return value >= 0 && value <= 0xffffff;
        case "choice": return value >= 0 && value < (field.options?.length ?? 0);
        default: return false;
    }
}

// Keep only editable metadata. Local export paths, object hashes and extra project data stay off the model wire.
export function nativeGame(state: RecordValue): Game | undefined {
    const settings = object(state.settings) ? state.settings : {};
    const section = object(settings.project_sections) ? settings.project_sections["studio.game"] : undefined;
    const game = state.native_game;
    if (game == null && section === undefined) return;
    if (!object(game) || typeof game.trusted !== "boolean") invalid();
    const schema = gameSchema(section);
    if (game.target !== schema.target) invalid();
    return { ...schema, trusted:game.trusted };
}

export function gameSchema(section: unknown): Omit<Game, "trusted"> {
    if (!object(section) || section.version !== 1 || !object(section.data)) invalid();
    const { target, fields, values, roles, positive_x_right } = section.data;
    if (typeof target !== "string" || !gameKey.test(target) ||
        (positive_x_right !== undefined && typeof positive_x_right !== "boolean") ||
        !Array.isArray(fields) || fields.length > 128 || !object(values) ||
        Object.keys(values).length !== fields.length || !object(roles) || Object.keys(roles).length > 1024) invalid();

    const keys = new Set<string>();
    const editable = fields.map((field): GameField => {
        if (!object(field) || typeof field.key !== "string" || !gameKey.test(field.key) ||
            keys.has(field.key) || !Object.hasOwn(values, field.key) || typeof field.type !== "string") invalid();
        keys.add(field.key);
        const { key, type, min, max, options } = field;
        const display = { key, label:label(field.label), group:label(field.group) };
        const value = values[key];
        if (type === "luau") {
            if (!gameSource(field.default) || !gameSource(value)) invalid();
            return { ...display, type, read_only:true };
        }
        const details: Limits = { type };
        if (type === "integer" || type === "number") {
            if (!numeric(type, min) || !numeric(type, max) || min >= max) invalid();
            details.min = min;
            details.max = max;
        } else if (type === "choice") {
            if (!Array.isArray(options) || !options.length || options.length > 128) invalid();
            details.options = options.map(label);
        }
        if (!accepts(details, field.default) || !accepts(details, value)) invalid();
        return { ...display, ...details, default:field.default, value };
    });
    const entities = new Set<string>();
    const bindings = Object.entries(roles).map(([name, item]) => {
        if (!roleName.test(name) || !object(item) || typeof item.entity !== "string" ||
            !uuid.test(item.entity) || entities.has(item.entity) || typeof item.required !== "boolean") invalid();
        entities.add(item.entity);
        const role: Game["roles"][string] = { entity:item.entity, required:item.required };
        if (item.ground !== undefined) {
            if (!object(item.ground)) invalid();
            const { min_scale, max_scale } = item.ground;
            if (typeof min_scale !== "number" || typeof max_scale !== "number" ||
                !(0.001 <= min_scale && min_scale < max_scale && max_scale <= 100000)) invalid();
            role.ground = { min_scale, max_scale };
        }
        return [name, role] as const;
    });
    return { target, positive_x_right, fields:editable, roles:Object.fromEntries(bindings) };
}

export function checkedGameValue(game: Game, key: unknown, value: unknown) {
    const field = game.fields.find(item => item.key === key);
    if (!field) throw new AgentError("E_UNSUPPORTED", "이 프로젝트에 등록된 게임 설정을 지정하세요.");
    if ("read_only" in field)
        throw new AgentError("E_UNSUPPORTED", "게임 모듈의 Luau 코드는 편집기에서 직접 수정하세요.");
    if (field.type === "color" && typeof value === "string" && /^#[0-9a-fA-F]{6}$/.test(value))
        value = Number.parseInt(value.slice(1), 16);
    if (!accepts(field, value))
        throw new AgentError("E_UNSUPPORTED", "게임 설정의 형식이나 허용 범위를 벗어났습니다.");
    return value;
}
