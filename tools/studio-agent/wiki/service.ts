import { existsSync, unlinkSync } from "node:fs";
import { isAbsolute, join, resolve } from "node:path";
import { AgentError, object, revision, type RecordValue } from "../../agent/protocol.ts";
import { atomicJson, digest, localProject, locked, readBinding, storePath, validRoot, type Binding } from "./connection.ts";
import { audit, collectEvidence } from "./evidence.ts";
import { checkedQuery } from "./protocol.ts";
import { automaticReference, cached, historyEntries, synchronize, validateEvidence, type Trigger } from "./sync.ts";
import { managedDir, openVault, type Note, type Vault } from "./vault.ts";
import { mapLinks, visibleText } from "./vault-markdown.ts";

function requireArgs(valid: unknown): asserts valid {
    if (!valid) throw new AgentError("E_ARGUMENT", "프로젝트 Wiki 요청 형식을 확인하세요.");
}

function bindingId(b: Binding) {
    return digest(JSON.stringify([b.project,b.id,b.root,b.share,b.automatic]));
}

function localStatus(b: Binding, status: RecordValue) {
    return { ...status, connected: true, local: b.root === join(b.project, "Wiki"), directory: b.root,
        binding_id: bindingId(b), share: b.share, automatic: b.automatic };
}

function outline(vault: Vault, query: string) {
    const hits = vault.search(query, 24).filter(hit => hit.score > 1 && automaticReference(hit.id));
    const designs = hits.filter(h => !vault.read(h.id).managed);
    const prioritized = [...new Set([...designs.slice(0, 3), ...hits])].slice(0, 5);
    if (!designs.length) {
        const first = vault.notes.find(n => !n.managed && /^(?:게임\s*)?(기획서?|개요|brief|overview)$/i.test(n.title));
        if (first) prioritized.unshift({ id: first.id, title: first.title, snippet: "", score: 0 });
    }
    const related = new Set<string>();
    const docs = prioritized.slice(0, 5).map(h => {
        const note = vault.read(h.id);
        const links = vault.graph(h.id, 1).nodes.slice(1)
            .filter(item => automaticReference(item.id) && (!note.managed || vault.read(item.id).managed))
            .slice(0,5).map(item => item.id);
        for (const target of links) related.add(target);
        const body = visibleText(note.body);
        return { id: h.id, kind: note.managed ? "implementation" : "design", excerpt: h.snippet.slice(0, 420).toWellFormed(),
            overview: body.slice(0, 700).toWellFormed(), related: links };
    });
    const context = [...related].filter(id => !docs.some(d => d.id === id)).slice(0, 3).map(id => {
        const item = vault.read(id);
        return { id, excerpt: visibleText(item.body).slice(0,360).toWellFormed() };
    });
    return { notes: docs, related: context };
}

function safeMemo(title: string, text: string) {
    text = text.replace(/\r\n?|[\u2028\u2029]/g,"\n");
    if (!/^[\p{L}\p{N}][\p{L}\p{N} _()-]{0,79}$/u.test(title) || title !== title.trim() ||
        !text.trim() || /[<>{}\[\]`\\]|(?:https?|obsidian|file|data|javascript):|(?:^|\n)\s*(?:---|~~~|%%)/i.test(text))
        throw new AgentError("E_ARGUMENT", "메모에는 짧은 제목과 일반 텍스트를 사용하세요. 노트 연결은 wiki_link로 추가하세요.");
    return "# " + title + "\n\n" + text.trim().split(/\r?\n/).map(line => "> " + line).join("\n") +
        "\n\n[[프로젝트 지도]] · [[기술 결정]]";
}

function page(n: Note, q: RecordValue) {
    const from = Number(q.offset ?? 0);
    if (from > n.body.length || (from && /[\uDC00-\uDFFF]/.test(n.body.charAt(from))))
        throw new AgentError("E_ARGUMENT", "문서의 다음 위치를 확인하세요.");
    let end = Math.min(n.body.length, from + Number(q.limit ?? 12000));
    if (/[\uDC00-\uDFFF]/.test(n.body.charAt(end))) end += 1;
    return { id: n.id, title: n.title, hash: n.hash, managed: n.managed, body: n.body.slice(from, end),
        next: end < n.body.length ? end : null };
}

async function query(vault: Vault, b: Binding, trigger: Trigger, q: RecordValue) {
    switch (q.op) {
        case "search":
            return { hits: vault.search(String(q.query ?? ""), Number(q.limit ?? 8)), warnings: vault.warnings };
        case "read":
            return page(vault.read(String(q.id)), q);
        case "graph":
            return vault.graph(String(q.id), Number(q.depth ?? 1));
        case "history": {
            const entries = historyEntries(vault);
            return { entries: entries.slice(0, Number(q.limit ?? 12)), total: entries.length };
        }
        case "audit":
        case "context": {
            const current = await collectEvidence(b.project, trigger.parameters);
            validateEvidence(b, current, trigger);
            const report = audit(current, vault.notes.filter(note => !note.managed),vault.skipped);
            const offset = Number(q.offset ?? 0);
            if (q.op === "audit") return { revision: current.revision, counts: report.counts,
                truncated: report.truncated, skipped:report.skipped, total: report.items.length,
                items: report.items.slice(offset, offset + Number(q.limit ?? 40)) };
            const selected = outline(vault, String(q.query));
            const included = new Set([...selected.notes,...selected.related].map(note => note.id));
            const open = report.items.filter(i => i.status !== "match" && included.has(i.source)).slice(0, 6)
                .map(i => ({ title:i.title, source:i.source, line:i.line, status:i.status, reason:i.reason.slice(0,160).toWellFormed() }));
            return { project: current.id, revision: current.revision, ...selected, audit: report.counts, open,
                truncated:report.truncated, skipped:report.skipped,
                digest: digest(JSON.stringify([current.fingerprint, vault.skipped, vault.notes.map(n => [n.id, n.hash])])) };
        }
        case "update":
        case "link": {
            validateEvidence(b, await collectEvidence(b.project), trigger);
            const note = q.op === "update"
                ? await vault.write("05 개발/메모/" + q.title, safeMemo(String(q.title), String(q.text)), String(q.expected_hash))
                : await vault.link(String(q.from), String(q.to), String(q.expected_hash));
            return { id: note.id, hash: note.hash, title: note.title, status: "succeeded" };
        }
        default: throw new AgentError("E_ARGUMENT", "등록되지 않은 문서 명령입니다.");
    }
}

export type WorkerMessage = {
    project: string; id: string; trigger: Trigger;
    action: RecordValue;
};

// The editor constructs this envelope. A pipe client only controls the inner, validated query.
export async function handleWiki({ project: input, id, trigger, action }: WorkerMessage): Promise<RecordValue> {
    requireArgs(typeof input === "string" && typeof id === "string" && object(action) &&
        object(trigger) && revision(trigger.revision) && typeof trigger.event === "string");
    const op = action.op;
    requireArgs(isAbsolute(input));
    // Broken project files must not prevent revocation. Expanding a grant still requires full validation.
    const administrative = op === "settings" || op === "detach" || op === "status";
    const project = administrative ? resolve(input) : localProject(input,id);
    const store = storePath(project,id);
    const changed = () => new AgentError("E_WIKI_BINDING_CHANGED", "다른 창에서 Wiki 연결을 변경했습니다. 연결 설정을 다시 확인하세요.");
    if (op !== "attach" && !existsSync(join(store, "binding.json"))) {
        if (action.expected_binding !== undefined) throw changed();
        if (op === "request" || op === "panel" || op === "manual")
            throw new AgentError("E_WIKI_OFF", "프로젝트 Wiki가 연결되지 않았습니다.");
        return { connected: false };
    }
    return locked(store, async () => {
        if (action.expected_binding !== undefined) {
            const current = readBinding(store,project,id);
            if (!current || bindingId(current) !== action.expected_binding) throw changed();
        }
        if (op === "detach") {
            unlinkSync(join(store, "binding.json"));
            return { connected: false };
        }
        let binding: Binding;
        if (op === "attach") {
            requireArgs(typeof action.directory === "string" && typeof action.automatic === "boolean" && typeof action.share === "boolean");
            binding = { project, id, version: 1, root: validRoot(project, action.directory, true),
                automatic: action.automatic, share: action.share };
            validateEvidence(binding, await collectEvidence(project), trigger);
        } else {
            const saved = readBinding(store, project, id);
            if (!saved) throw new AgentError("E_WIKI_OFF", "프로젝트 Wiki 연결을 확인하세요.");
            binding = saved;
            if (op === "status") {
                const previous = cached(store, binding);
                return localStatus(binding, { ...previous?.status, writes:0, paused:!binding.automatic, cached:true });
            }
            if (op === "settings") {
                requireArgs(typeof action.share === "boolean" && typeof action.automatic === "boolean");
                binding = { ...saved, share: action.share, automatic: action.automatic };
                // Apply restrictions immediately, but validate the destination before granting more access.
                if ((saved.share && !binding.share) || (saved.automatic && !binding.automatic)) {
                    atomicJson(store, "binding.json", { ...saved, share:saved.share && binding.share,
                        automatic:saved.automatic && binding.automatic });
                    if ((!binding.share || saved.share) && (!binding.automatic || saved.automatic))
                        return localStatus(binding,{...cached(store,binding)?.status,writes:0,paused:!binding.automatic});
                }
                localProject(project,id);
            }
            if (op === "request" && !binding.share)
                throw new AgentError("E_WIKI_PRIVATE", "이 프로젝트에서 AI 문서 참조가 꺼져 있습니다.");
            if (!binding.automatic && (op === "open" || op === "sync")) {
                const prev = cached(store, binding);
                return localStatus(binding, { ...prev?.status, writes: 0, paused: true });
            }
            validRoot(project, binding.root, false);
        }
        const vault = await openVault(binding.root, id, op === "attach");
        if (op === "settings" && !binding.automatic) {
            validateEvidence(binding, await collectEvidence(project), trigger);
            const prev = cached(store,binding);
            atomicJson(store,"binding.json",binding);
            return localStatus(binding,{...prev?.status,writes:0,paused:true});
        }
        if (op === "request" || op === "panel") {
            const q = checkedQuery(action.query);
            if (op === "panel") {
                requireArgs(q.op === "read" || q.op === "search");
                if (q.op === "read") {
                    const note = vault.read(String(q.id));
                    // A single scan supplies the preview and its neighbors from the same generation.
                    const navigation = { graph:vault.graph(note.id,1), hits:vault.search(String(action.search ?? ""),32) };
                    const body = note.managed
                        ? mapLinks(note.body.replace(/^<!-- (?:\/?machstudio:(?:generated|links)|wiki-state)(?: [0-9a-f]{64})? -->\r?\n?/gm, ""),
                            ({name,alias,anchor}) => (alias || name.split("/").at(-1) || name) + anchor)
                        : note.body;
                    if (typeof action.line === "number" && !note.managed) {
                        requireArgs(Number.isSafeInteger(action.line) && action.line >= 1 && action.line <= 524288);
                        const lines = body.split(/\r\n?|\n/);
                        const start = Math.max(0, action.line - 6), end = Math.min(lines.length, action.line + 8);
                        if (action.line > lines.length || (action.hash && action.hash !== note.hash))
                            throw new AgentError("E_WIKI_STALE","기획서가 바뀌었습니다. 다시 동기화하세요.");
                        const excerpt = lines.slice(start,end).map((s,i) => (start+i+1 === action.line ? "▶ " : "    ") +
                            (start+i+1) + "   " + s.slice(0,640)).join("\n");
                        return { ...navigation, ...page({ ...note, body:excerpt },q), line:action.line,
                            selected:lines[action.line-1].replace(/<!--.*?-->/g,"").trim().slice(0,640) };
                    }
                    return { ...navigation, ...page({ ...note, body }, q) };
                }
            }
            return query(vault, binding, trigger, q);
        }
        requireArgs(["open", "attach", "sync", "manual", "settings"].includes(String(op)));
        if (op === "attach" && !action.directory) await vault.seed();
        const status = await synchronize(vault, store, binding, trigger);
        if (op === "attach" || op === "settings") atomicJson(store, "binding.json", binding);
        return localStatus(binding, status);
    });
}
