import { posix } from "node:path";
import { AgentError } from "../../agent/protocol.ts";
import { conflict, guarded, hash, key, limits, loadFiles, managedDir, managedId, publish, seedFile, seedId, tooLarge } from "./vault-fs.ts";
import { Index, Names, type Note } from "./vault-index.ts";
import { mapLinks, parts, replaceRegion } from "./vault-markdown.ts";

export { managedDir, type Note };

export async function openVault(root: string, projectId: string, init = false): Promise<Vault> {
    return guarded(() => {
        const warnings: string[] = [];
        const source = loadFiles(root, projectId, init, warnings);
        return new Vault(projectId, source, warnings);
    });
}

export class Vault {
    readonly root: string;
    readonly notes: Note[] = [];
    readonly warnings: string[];
    readonly skipped: number;
    #project: string;
    #prefix: string;
    #total: number;
    #byId = new Map<string, Note>();
    #names?: Names;
    #planned: string[] = [];
    #index?: Index;

    constructor(project: string, source: ReturnType<typeof loadFiles>, warnings: string[]) {
        this.#project = project;
        this.#prefix = source.prefix;
        this.#total = source.total;
        this.root = source.root;
        this.skipped = source.skipped;
        this.warnings = warnings;
        for (const [id, body] of [...source.files].sort(([a], [b]) => a.localeCompare(b, "ko"))) {
            if (this.#byId.has(key(id))) throw conflict();
            const note = this.#remember(id, body);
            if (!note.managed && id.startsWith(managedDir + "/") && warnings.length < 16)
                warnings.push("자동 영역을 확인할 수 없어 읽기 전용으로 유지합니다. " + id);
        }
    }

    #remember(id: string, body: string): Note {
        const generated = id.startsWith(managedDir + "/") ? parts(this.#project, id, body)?.generated.text : undefined;
        const note: Note = Object.freeze({ id, title: posix.basename(id), body, hash: hash(body), managed: generated !== undefined,
            ...(generated === undefined ? {} : { generated }) });
        const previous = this.#byId.get(key(id));
        if (previous) this.notes[this.notes.indexOf(previous)] = note;
        else this.notes.push(note);
        this.#byId.set(key(id), note);
        if (!previous && !this.#planned.includes(id)) this.#names = undefined;
        this.#index = undefined;
        return note;
    }

    plan(names: string[]) {
        if (names.length > limits.notes) throw tooLarge();
        const ids = names.map(managedId);
        if (new Set(ids.map(key)).size !== ids.length) throw conflict();
        for (const id of ids) this.#check(id);
        this.#names = new Names(this.#prefix, this.notes, ids);
        this.#planned = ids;
        this.#index = undefined;
    }

    #lookup() { return this.#names ??= new Names(this.#prefix, this.notes, this.#planned); }
    #catalog() { return this.#index ??= new Index(this.#lookup(), this.notes, this.warnings); }

    search(query: string, limit = 8) {
        if (typeof query !== "string" || query.length > 4096) throw new AgentError("E_ARGUMENT", "Invalid wiki search");
        return this.#catalog().search(query, limit);
    }

    read(id: string): Note {
        const note = typeof id === "string" && (this.#byId.get(key(id)) ?? this.#byId.get(key(id.replace(/\.md$/i, ""))));
        if (!note) throw new AgentError("E_WIKI_NOTE", "현재 프로젝트에서 문서를 찾을 수 없습니다.");
        return note;
    }

    graph(id: string, depth = 1) { return this.#catalog().graph(this.read(id).id, depth); }

    async seed(): Promise<void> {
        if (this.notes.some(note => !note.managed)) return;
        const link = this.#lookup().link(seedId, managedId("프로젝트 지도"));
        const draft = [
            "# 게임 기획", "", "이 문서는 개발자가 직접 작성합니다. MachStudio는 이 기획서를 읽고 자동 문서만 갱신합니다.",
            "", "구현 상태와 관련 시스템 → " + link, "",
            "수용 조건에는 체크리스트를 작성하세요. 이동 속도(m/s), 공격력, 카메라 형식 등은 자동 대조하고 체감은 직접 확인합니다.",
            "",
            "## 게임 개요", "", "## 핵심 루프", "", "## 전투", "", "## 성장", "", "## 콘텐츠", "", "## 수용 조건", "",
        ].join("\n");
        if (guarded(() => seedFile(this.root, this.#project, draft))) {
            this.#total += Buffer.byteLength(draft);
            this.#remember(seedId, draft);
        }
    }

    #check(id: string, expected?: string) {
        const prior = this.#byId.get(key(id));
        if ((prior && (prior.id !== id || !prior.managed)) ||
            (expected !== undefined && (prior?.hash ?? "") !== expected)) throw conflict();
        return prior;
    }

    #save(id: string, before: Note | undefined, body: string): Note {
        const bytes = Buffer.byteLength(body);
        const total = this.#total + bytes - Buffer.byteLength(before?.body ?? "");
        if (bytes > limits.note || total > limits.total || (!before && this.notes.length >= limits.notes)) throw tooLarge();
        guarded(() => publish(this.root, this.#project, id, before?.body, body));
        this.#total = total;
        return before?.body === body ? before : this.#remember(id, body);
    }

    async write(name: string, body: string, expectedHash?: string): Promise<Note> {
        const id = managedId(name);
        const before = this.#check(id, expectedHash);
        if (typeof body !== "string" || !body.trim()) throw new AgentError("E_ARGUMENT", "Empty wiki note");
        if (Buffer.byteLength(body) > limits.note) throw tooLarge();
        const text = this.#lookup().qualify(id, body);
        return this.#save(id, before, replaceRegion(this.#project, id, before?.body, "generated", text));
    }

    async link(from: string, to: string, expectedHash: string): Promise<Note> {
        const a = this.read(from);
        const b = this.read(to);
        if (a.id === b.id || !a.managed || !expectedHash) throw conflict();
        this.#check(a.id, expectedHash);
        const names = this.#lookup();
        const original = parts(this.#project, a.id, a.body)!.links.text;
        let linked = false;
        mapLinks(original, link => {
            if (names.resolve(a.id, link.name) === b.id) linked = true;
            return undefined;
        });
        if (linked) return this.#save(a.id, a, a.body);
        const text = (original || "## 연결한 문서\n") + "\n- " + names.link(a.id, b.id);
        return this.#save(a.id, a, replaceRegion(this.#project, a.id, a.body, "links", text));
    }
}
