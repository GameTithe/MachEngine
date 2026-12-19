export type RecordValue = Record<string, unknown>;
export type Reply = { result: RecordValue; project_revision: number };
export type Profile = RecordValue & { preset: { id: string }; settings: RecordValue };

export class AgentError extends Error {
    readonly code: string;
    constructor(code: string, message: string) {
        super(message);
        this.code = code;
    }
}

export function object(value: unknown): value is RecordValue {
    return typeof value === "object" && value !== null && !Array.isArray(value);
}

export function revision(value: unknown): value is number {
    return typeof value === "number" && Number.isSafeInteger(value) && value >= 0;
}

export function hashString(value: unknown): value is string {
    return typeof value === "string" && /^[a-f0-9]{64}$/.test(value);
}
