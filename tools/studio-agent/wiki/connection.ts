import { createHash, randomUUID } from "node:crypto";
import {
    closeSync, existsSync, lstatSync, mkdirSync, openSync, readFileSync, realpathSync,
    renameSync, unlinkSync, writeFileSync, type Stats,
} from "node:fs";
import { homedir } from "node:os";
import { basename, dirname, isAbsolute, join, parse, relative, resolve, sep } from "node:path";
import { AgentError, object } from "../../agent/protocol.ts";

export type Binding = {
    project: string; id: string; root: string; automatic: boolean; share: boolean; version: 1;
};

export function digest(text: string | Buffer): string {
    return createHash("sha256").update(text).digest("hex");
}

function key(path: string) {
    return process.platform === "win32" ? path.toLowerCase() : path;
}

export function inspect(path: string): Stats | undefined {
    const info = lstatSync(path, { throwIfNoEntry: false });
    if (info?.isSymbolicLink() || (info?.isFile() && info.nlink !== 1))
        throw new AgentError("E_WIKI_PATH", "연결된 파일이나 폴더를 경유할 수 없습니다.");
    return info;
}

export function readSmall(file: string, limit: number): Buffer | undefined {
    const info = inspect(file);
    if (!info) return undefined;
    if (!info.isFile() || info.size > limit) throw new AgentError("E_WIKI_FILE", "기록 형식이나 파일 크기를 확인하세요.");
    return readFileSync(file);
}

function checkedDirectory(path: string) {
    if (!isAbsolute(path) || !inspect(path)?.isDirectory()) throw new AgentError("E_WIKI_PATH", "존재하는 폴더를 선택하세요.");
    const full = realpathSync.native(path);
    if (key(full) !== key(resolve(path))) throw new AgentError("E_WIKI_PATH", "폴더의 실제 경로로 연결하세요.");
    return full;
}

function contains(parent: string, path: string) {
    const sub = relative(parent, path);
    return !isAbsolute(sub) && sub !== ".." && !sub.startsWith(".." + sep);
}

export function localProject(path: string, id: string): string {
    const project = checkedDirectory(path);
    const contents = readSmall(join(project, "project.maha.json"), 32 * 1024 * 1024);
    if (!contents || !/^[\da-f]{8}-(?:[\da-f]{4}-){3}[\da-f]{12}$/i.test(id) ||
        JSON.parse(contents.toString("utf8")).project_id !== id)
        throw new AgentError("E_WIKI_PROJECT", "게임 프로젝트가 바뀌었습니다. 다시 열어 주세요.");
    return project;
}

// Project files cannot grant access to a vault. Each physical copy must be connected locally.
export function storePath(project: string, id: string) {
    const home = process.env.MAHA_WIKI_HOME ||
        join(process.env.LOCALAPPDATA || join(homedir(), ".local", "share"), "MachEngine", "Studio", "Wiki");
    if (!isAbsolute(home) || contains(project, home)) throw new AgentError("E_WIKI_PATH", "Wiki 연결 정보를 게임 외부에 저장하세요.");
    return join(home, digest(key(project) + "\n" + id));
}

export function validRoot(project: string, input: string, allowNew: boolean): string {
    const local = join(project, "Wiki");
    const path = input || local;
    if (!isAbsolute(path) || path.includes("\0") || (process.platform === "win32" &&
        (!/^[a-zA-Z]:[\\/]/.test(path) || path.slice(2).includes(":"))))
        throw new AgentError("E_WIKI_PATH", "로컬 프로젝트 폴더의 절대 경로가 필요합니다.");
    if (!input && allowNew && !inspect(local)) mkdirSync(local);
    const root = checkedDirectory(path);
    if (contains(root, project) || dirname(root) === root || (contains(project, root) && key(root) !== key(local)))
        throw new AgentError("E_WIKI_PATH", "게임 안에서는 Wiki 폴더만 연결할 수 있습니다.");
    for (let p = root; p !== dirname(p); p = dirname(p)) {
        if (key(p) !== key(project) && (existsSync(join(p, "project.maha.json")) ||
            existsSync(join(p, "MachEngine.md")) || (existsSync(join(p, "OBSIDIAN_GUIDE.md")) &&
            existsSync(join(p, "engine")) && key(root) !== key(local) && !contains(join(p, "out"), root))))
            throw new AgentError("E_WIKI_PROJECT", "다른 프로젝트나 엔진의 폴더를 연결할 수 없습니다.");
    }
    return root;
}

export function readBinding(store: string, project: string, id: string): Binding | undefined {
    if (!inspect(store)) return undefined;
    checkedDirectory(store);
    const data = readSmall(join(store, "binding.json"), 32 * 1024);
    if (!data) return undefined;
    const item: unknown = JSON.parse(data.toString("utf8"));
    if (!object(item) || item.version !== 1 || item.id !== id || typeof item.project !== "string" ||
        key(item.project) !== key(project) || typeof item.root !== "string" || !item.root ||
        typeof item.automatic !== "boolean" || typeof item.share !== "boolean")
        throw new AgentError("E_WIKI_BINDING", "연결 정보가 바뀌었습니다. 게임 프로젝트에서 다시 연결하세요.");
    return item as Binding;
}

export function atomicJson(store: string, file: string, data: unknown) {
    const target = join(store, file);
    inspect(target);
    const tmp = join(store, randomUUID() + ".tmp");
    try {
        writeFileSync(tmp, JSON.stringify(data), { flag: "wx", mode: 0o600 });
        renameSync(tmp, target);
    } finally {
        if (existsSync(tmp)) unlinkSync(tmp);
    }
}

export async function locked<T>(store: string, work: () => Promise<T>): Promise<T> {
    mkdirSync(store, { recursive: true, mode: 0o700 });
    checkedDirectory(store);
    const path = join(store, "write.lock");
    let fd: number;
    for (let n = 0; ; n++) {
        try {
            fd = openSync(path, "wx", 0o600);
            break;
        } catch (error) {
            if ((error as NodeJS.ErrnoException).code !== "EEXIST" || n >= 60)
                throw new AgentError("E_WIKI_BUSY", "다른 편집기의 Wiki 작업이 끝난 뒤 다시 시도하세요.");
            const stat = inspect(path);
            if (stat && Date.now() - stat.mtimeMs > 120000) {
                const pid = Number(readSmall(path, 32)?.toString());
                if (!Number.isSafeInteger(pid) || pid <= 0) throw new AgentError("E_WIKI_BUSY", "Wiki 잠금 상태를 확인하세요.");
                try { process.kill(pid, 0); }
                catch (e) {
                    if ((e as NodeJS.ErrnoException).code === "ESRCH" && inspect(path)?.ino === stat.ino) {
                        unlinkSync(path);
                        continue;
                    }
                }
            }
            await new Promise(r => setTimeout(r, 30));
        }
    }
    try {
        writeFileSync(fd, String(process.pid));
        return await work();
    } finally {
        closeSync(fd);
        unlinkSync(path);
    }
}

function gitText(dir: string, file: string, cap = 512) {
    return readSmall(join(dir, file), cap)?.toString("utf8").trimEnd();
}

function gitTarget(base: string, path: string | undefined) {
    if (!path || /[\x00-\x1f]/.test(path) || /^[\\/]{2}/.test(path)) return undefined;
    if (process.platform === "win32" && /:/.test(path.replace(/^[a-z]:[\\/]/i, ""))) return undefined;
    return resolve(base, path);
}

function linkedHead(project: string, marker: string) {
    const pointer = gitText(project, ".git", 8192);
    if (!pointer?.startsWith("gitdir: ")) return undefined;
    const admin = gitTarget(project, pointer.slice(8));
    if (!admin || basename(dirname(admin)) !== "worktrees") return undefined;
    const common = dirname(dirname(admin));
    if (basename(common) !== ".git") return undefined;
    // An untrusted project cannot redirect the reader through a junction or a different checkout.
    let dir = parse(admin).root;
    for (const part of admin.slice(dir.length).split(sep)) {
        dir = join(dir, part);
        if (!inspect(dir)?.isDirectory()) return undefined;
    }
    const owner = gitTarget(admin, gitText(admin, "gitdir", 8192));
    const shared = gitTarget(admin, gitText(admin, "commondir", 8192));
    if (!owner || key(owner) !== key(marker) || !shared || key(shared) !== key(common)) return undefined;
    return readHead(admin, common);
}

// Never invoke hooks, a credential helper, or a project-specified Git executable.
export function gitHead(project: string): string | undefined {
    const marker = join(project, ".git");
    const info = inspect(marker);
    if (info?.isDirectory()) return readHead(marker, marker);
    if (!info?.isFile()) return undefined;
    try {
        return linkedHead(project, marker);
    } catch {
        // A stale or inaccessible worktree registration must not block saving the Wiki.
        return undefined;
    }
}

function readHead(admin: string, common: string) {
    let head = gitText(admin, "HEAD");
    if (head?.startsWith("ref: ")) {
        const ref = head.slice(5);
        if (!/^refs\/heads\/[\p{L}\p{N}\p{M}_.\-/]+$/u.test(ref) ||
            ref.split("/").some(p => !p || p.startsWith(".") || p.endsWith(".") || p.includes(".."))) return undefined;
        let parent = common;
        for (const part of ref.split("/").slice(0, -1)) {
            parent = join(parent, part);
            if (inspect(parent) && !inspect(parent)?.isDirectory()) return undefined;
        }
        head = gitText(common, ref) ?? gitText(common, "packed-refs", 1024 * 1024)?.split(/\r?\n/)
            .find(line => line.endsWith(" " + ref))?.split(" ")[0];
    }
    return head && /^(?:[a-f0-9]{40}|[a-f0-9]{64})$/.test(head) ? head : undefined;
}
