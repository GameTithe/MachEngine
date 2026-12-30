import { posix } from "node:path";
import { AgentError } from "../../agent/protocol.ts";
import { conflict, key, limits, managedDir, tooLarge } from "./vault-fs.ts";
import { mapLinks, metadata, wikiLink } from "./vault-markdown.ts";

export type Note = { id: string; title: string; body: string; managed: boolean; hash: string; generated?: string };
type Lookup = Map<string, string | undefined>;
const titleOf = (id: string) => posix.basename(id);
const byId = (a: Note, b: Note) => a.id.localeCompare(b.id, "ko");
const inScope = (id: string) => id.startsWith(managedDir + "/");

function add(map: Lookup, name: string, id: string) {
    const k = key(name);
    map.set(k, !map.has(k) || map.get(k) === id ? id : undefined);
}

export class Names {
    prefix: string;
    #ids = new Map<string, string>();
    #titles: Lookup = new Map();
    #generated = new Map<string, { depth: number; id?: string }>();
    #planned: Lookup = new Map();
    #aliases: Lookup = new Map();

    constructor(prefix: string, notes: Note[], planned: string[]) {
        this.prefix = prefix ? prefix + "/" : "";
        const index = (id: string) => {
            const k = key(id);
            if (this.#ids.has(k) && this.#ids.get(k) !== id) throw conflict();
            this.#ids.set(k, id);
            add(this.#titles, titleOf(id), id);
            if (inScope(id)) {
                // A memo can share a title with a project-level system page.
                const name = key(titleOf(id));
                const depth = id.split("/").length;
                const before = this.#generated.get(name);
                if (!before || before.depth > depth) this.#generated.set(name, { depth, id });
                else if (before.depth === depth && before.id !== id) before.id = undefined;
            }
        };
        for (const note of notes) {
            index(note.id);
            for (const alias of metadata(note.body).aliases) add(this.#aliases, alias, note.id);
        }
        for (const id of planned) {
            index(id);
            add(this.#planned, titleOf(id), id);
        }
    }

    resolve(from: string, name: string): string | undefined {
        const path = key(name).replace(/\.md$/, "");
        if (this.prefix && path.startsWith(key(this.prefix))) return this.#ids.get(path.slice(key(this.prefix).length));
        if (/^\.\.?\//.test(path)) return this.#ids.get(key(posix.join(posix.dirname(from), path)));
        if (path.includes("/")) return this.#ids.get(path.replace(/^\//, ""));
        if (inScope(from) && this.#planned.has(path)) return this.#planned.get(path);
        if (inScope(from) && this.#generated.has(path)) return this.#generated.get(path)?.id;
        return this.#ids.get(path) ?? (this.#titles.has(path) ? this.#titles.get(path) : this.#aliases.get(path));
    }

    link(from: string, to: string, anchor = "", label = "", table = false) {
        // Plain [[전투]] can point at another game with the same title in a shared vault.
        let path = this.prefix + to;
        if (!path.includes("/")) path = posix.relative(posix.dirname(from), to);
        return wikiLink(path, label || titleOf(to) + anchor, anchor, table);
    }

    qualify(id: string, body: string) {
        let bytes = 0;
        return mapLinks(body, link => {
            const target = this.resolve(id, link.name);
            if (!target) return;
            const text = this.link(id, target, link.anchor, link.alias, link.table);
            bytes += Buffer.byteLength(text);
            if (bytes > limits.note) throw tooLarge();
            return text;
        });
    }
}

function bounded(value: number, min: number, max: number) {
    if (!Number.isInteger(value) || value < min || value > max) throw new AgentError("E_ARGUMENT", "Wiki range is invalid");
}

function tokens(query: string) {
    const words = new Set<string>();
    for (const word of query.match(/[\p{L}\p{N}_]+/gu) ?? []) {
        if (/^(만들어|보여|설정|알려|추가|변경|수정|해|해줘|해주세요|설명해줘|줘|주세요)$/.test(word)) continue;
        words.add(word);
        const stem = word.replace(/(한테|에서|에게|으로|하고|까지|부터|이랑|처럼|은|는|이|가|을|를|에|의|과|와|로|도)$/, "");
        if (stem) words.add(stem);
        if (words.size >= 16) break;
    }
    return [...words];
}

function snippet(text: string, terms: string[]) {
    const source = text.replace(/\s+/g, " ").trim();
    const normalized = key(source);
    let first = source.length;
    for (const term of terms) {
        const at = normalized.indexOf(term);
        if (at >= 0) first = Math.min(first, at);
    }
    const start = first === source.length ? 0 : Math.max(0, first - 72);
    return ((start ? "…" : "") + source.slice(start, start + 230) + (source.length > start + 230 ? "…" : "")).toWellFormed();
}

export class Index {
    #notes = new Map<string, Note>();
    #sources = new Map<string, string>();
    #out = new Map<string, Set<string>>();
    #neighbors = new Map<string, Set<string>>();
    #records: { note: Note; fields: string[]; text: string }[] = [];

    constructor(names: Names, notes: Note[], warnings: string[]) {
        let edges = 0;
        for (const note of notes) {
            this.#notes.set(note.id, note);
            this.#out.set(note.id, new Set());
            this.#neighbors.set(note.id, new Set());
        }
        for (const note of [...notes].sort(byId)) {
            const { aliases, headings } = metadata(note.body);
            const body = note.body.replace(/^<!-- (?:\/?machstudio:|wiki-state ).*? -->[ \t]*$/gm, "");
            const source = mapLinks(body, ({ name, alias }) => {
                const to = names.resolve(note.id, name);
                const targets = this.#out.get(note.id)!;
                if (edges < 32768 && to && this.#notes.has(to) && note.id !== to && !targets.has(to)) {
                    targets.add(to);
                    this.#neighbors.get(note.id)!.add(to);
                    this.#neighbors.get(to)!.add(note.id);
                    edges++;
                }
                return alias || titleOf(name);
            });
            this.#sources.set(note.id, source);
            this.#records.push({ note, fields: [note.title, ...aliases, ...headings].map(key), text: key(source) });
        }
        const warning = "링크 32,768개까지 그래프에 반영했습니다.";
        if (edges >= 32768 && !warnings.includes(warning)) warnings.push(warning);
    }

    graph(id: string, depth: number) {
        bounded(depth, 0, 4);
        const ids = new Set([id]);
        let queue = [id];
        let truncated = false;
        for (let level = 0; level < depth && queue.length; level++) {
            const next: string[] = [];
            for (const from of queue) {
                for (const to of this.#neighbors.get(from)!) {
                    if (ids.has(to)) continue;
                    if (ids.size >= 128) { truncated = true; break; }
                    ids.add(to);
                    next.push(to);
                }
            }
            queue = next;
        }
        const nodes = [...ids].map(id => ({ id, title: this.#notes.get(id)!.title }));
        const edges: { from: string; to: string }[] = [];
        for (const from of ids) for (const to of this.#out.get(from)!) {
            if (!ids.has(to)) continue;
            if (edges.length >= 1024) { truncated = true; break; }
            edges.push({ from, to });
        }
        return { nodes, edges, ...(truncated ? { truncated } : {}) };
    }

    search(query: string, limit: number) {
        bounded(limit, 1, 32);
        const phrase = key(query.trim());
        const terms = [...new Set([phrase, ...tokens(phrase)])].filter(Boolean);
        const scores = new Map<string, number>();
        for (const { note, fields, text } of this.#records) {
            let score = 0;
            for (const term of terms) {
                const points = (fields[0] === term ? 80 : fields[0].includes(term) ? 40 :
                    fields.some(field => field.includes(term)) ? 25 : text.includes(term) ? 10 : key(note.id).includes(term) ? 5 : 0);
                score += term === phrase ? points * 3 : points;
            }
            if (score || !phrase) scores.set(note.id, score);
        }
        if (phrase) {
            // One hop adds related context without filling the result with the whole graph.
            for (const id of [...scores.keys()]) for (const other of this.#neighbors.get(id)!) {
                if (!scores.has(other)) scores.set(other, 1);
            }
        }
        return [...scores.keys()].sort((a, b) => scores.get(b)! - scores.get(a)! || a.localeCompare(b, "ko"))
            .slice(0, limit).map(id => {
                const note = this.#notes.get(id)!;
                return { id, title: note.title, snippet: snippet(this.#sources.get(id)!, terms), score: scores.get(id)! };
            });
    }
}
