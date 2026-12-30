import { createHash, randomUUID } from "node:crypto";
import { closeSync, constants, fstatSync, fsyncSync, linkSync, lstatSync, mkdirSync, openSync, opendirSync,
    readSync, realpathSync, renameSync, unlinkSync, writeFileSync } from "node:fs";
import { basename, dirname, isAbsolute, join, parse, relative, resolve, sep } from "node:path";
import { AgentError, object } from "../../agent/protocol.ts";

export const managedDir = "MachStudio";
export const seedId = "01 기획서/게임 기획";
export const limits = { note: 512 * 1024, total: 24 * 1024 * 1024, notes: 4096 };
const owner = ".owner.json";
const invalid = /[\x00-\x1f\\/:*?"<>|]|^[. ]|[. ]$|^(?:con|conin\$|conout\$|prn|aux|nul|(?:com|lpt)[0-9¹²³])(?:\.|$)/i;
const stat = (path: string) => lstatSync(path, { throwIfNoEntry: false, bigint: true });
const same = (a: string, b: string) => relative(a, b) === "";
const unsafe = () => new AgentError("E_WIKI_SCOPE", "이 프로젝트 전용 폴더와 일반 파일만 사용할 수 있습니다.");
export const conflict = () => new AgentError("E_WIKI_CONFLICT", "문서가 변경됐거나 자동 영역이 손상됐습니다. 원문을 확인하고 다시 읽어 주세요.");
export const tooLarge = () => new AgentError("E_WIKI_LIMIT", "위키 크기나 항목 수 제한을 초과했습니다.");
export const hash = (text: string) => createHash("sha256").update(text, "utf8").digest("hex");
export const key = (text: string) => text.normalize("NFC").toLowerCase();

export function managedId(name: string): string {
    if (!name || typeof name !== "string" || !name.isWellFormed() || name.length > 500 || /\.md$/i.test(name) ||
        /[#^[\]\p{Cf}\p{Zl}\p{Zp}]/u.test(name) || name.split("/").length > 16 || name.split("/").some(part =>
            !part || invalid.test(part) || key(part) === "project.maha.json" || Buffer.byteLength(part) > 200)) throw unsafe();
    return managedDir + "/" + name;
}

function directory(path: string): void {
    const info = stat(path);
    if (!info?.isDirectory() || info.isSymbolicLink() || !same(path, realpathSync.native(path))) throw unsafe();
}

function regular(path: string, max: number): string {
    const before = stat(path);
    if (!before?.isFile() || before.nlink !== 1n || !same(path, realpathSync.native(path))) throw unsafe();
    if (before.size > max) throw tooLarge();
    const fd = openSync(path, constants.O_RDONLY | (constants.O_NOFOLLOW ?? 0));
    try {
        const check = () => {
            const now = fstatSync(fd, { bigint: true });
            if (before.dev !== now.dev || before.ino !== now.ino || before.size !== now.size ||
                before.mtimeNs !== now.mtimeNs || now.nlink !== 1n) throw conflict();
        };
        check();
        const bytes = Buffer.alloc(Number(before.size));
        let p = 0;
        while (p < bytes.length) {
            const n = readSync(fd, bytes, p, bytes.length - p, null);
            if (!n) throw conflict();
            p += n;
        }
        check();
        return new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(bytes);
    } finally { closeSync(fd); }
}

function rootInfo(input: string, project: string) {
    if (!isAbsolute(input) || !input.isWellFormed() || /^(?:\\\\|\/\/)/.test(input) ||
        (process.platform === "win32" && !/^[A-Za-z]:[\\/]/.test(input))) throw unsafe();
    const root = resolve(input);
    const drive = parse(root).root;
    if (root === drive || key(basename(root)) === "projects" || key(basename(root)) === "machengine") throw unsafe();
    let current = drive;
    let vault = root;
    let local = false;
    for (const part of root.slice(drive.length).split(sep)) {
        if (invalid.test(part)) throw unsafe();
        current = join(current, part);
        directory(current);
        if (stat(join(current, "MachEngine.md"))) throw unsafe();
        const manifest = join(current, "project.maha.json");
        if (stat(manifest)) {
            if (current !== dirname(root) || basename(root) !== "Wiki") throw unsafe();
            const game: unknown = JSON.parse(regular(manifest, 32 << 20));
            if (!object(game) || game.project_id !== project) throw unsafe();
            local = true;
        }
        if (stat(join(current, ".obsidian"))) {
            // Only a game's own Wiki can be a complete vault. Never index a shared vault.
            if (current === root && !local) throw unsafe();
            vault = current;
        }
        if (current !== root) {
            const parent = join(current, managedDir);
            if (stat(parent)?.isDirectory() && stat(join(parent, owner))) throw unsafe();
        }
    }
    if (stat(join(root, "toolchain.lock.json"))) throw unsafe();
    const prefix = relative(vault, root).split(sep).join("/");
    if (/[#[\]^]/.test(prefix)) throw unsafe();
    return { root: realpathSync.native(root), prefix, local };
}

function verifyOwner(root: string, project: string) {
    const scope = join(root, managedDir);
    directory(scope);
    const marker: unknown = JSON.parse(regular(join(scope, owner), 512));
    if (!object(marker) || marker.version !== 1 || marker.project_id !== project) throw unsafe();
}

export function guarded<T>(action: () => T): T {
    try { return action(); }
    catch (error) {
        if (error instanceof AgentError) throw error;
        if (object(error) && error.code === "EEXIST") throw conflict();
        throw new AgentError("E_WIKI_IO", "위키 파일을 읽거나 저장할 수 없습니다. 프로젝트 연결과 파일 권한을 확인해 주세요.");
    }
}

export function loadFiles(input: string, project: string, init: boolean, warnings: string[]) {
    if (!/^[a-f\d]{8}(?:-[a-f\d]{4}){3}-[a-f\d]{12}$/i.test(project)) throw unsafe();
    const info = rootInfo(input, project);
    const { root } = info;
    const scope = join(root, managedDir);
    const present = stat(scope);
    if (present) verifyOwner(root, project);
    else if (!init) throw unsafe();

    const files = new Map<string, string>();
    const names = new Set<string>();
    let total = 0;
    let entries = 0;
    let skipped = 0;
    function scan(folder: string, depth: number, generated = false) {
        if (depth > 20) throw tooLarge();
        directory(folder);
        const dir = opendirSync(folder);
        try {
            for (let entry = dir.readSync(); entry; entry = dir.readSync()) {
                if (++entries > 32768) throw tooLarge();
                const name = entry.name;
                const lower = key(name);
                if (lower === ".obsidian" && depth === 0 && info.local) continue;
                if ([".obsidian", "project.maha.json"].includes(lower) || (lower === "machengine.md" && !generated) ||
                    (lower === owner && key(basename(folder)) === key(managedDir) && !same(scope, folder))) throw unsafe();
                if (name.startsWith(".")) continue;
                const file = join(folder, name);
                if (entry.isSymbolicLink() || invalid.test(name)) { skipped++; continue; }
                if (entry.isDirectory()) { scan(file, depth + 1, generated || same(scope, file)); continue; }
                if (!entry.isFile() || !lower.endsWith(".md")) continue;
                const id = relative(root, file).slice(0, -3).split(sep).join("/");
                if (id.length > 640) { skipped++; continue; }
                if (files.size >= limits.notes) throw tooLarge();
                const attributes = stat(file);
                if (attributes?.nlink !== 1n || attributes.size > limits.note) { skipped++; continue; }
                let text: string;
                try { text = regular(file, limits.note); }
                catch (e) {
                    if (!(e instanceof TypeError)) throw e;
                    skipped++;
                    continue;
                }
                total += Buffer.byteLength(text);
                if (total > limits.total) throw tooLarge();
                if (names.has(key(id))) throw conflict();
                names.add(key(id));
                files.set(id, text);
            }
        } finally { dir.closeSync(); }
    }
    scan(root, 0);
    if (skipped) warnings.push("링크, 큰 파일 또는 읽을 수 없는 항목 " + skipped + "개를 검색에서 제외했습니다.");
    if (!present) {
        rootInfo(root, project);
        mkdirSync(scope);
        directory(scope);
        writeFileSync(join(scope, owner), JSON.stringify({ version: 1, project_id: project }) + "\n",
            { flag: "wx", mode: 0o600 });
    }
    verifyOwner(root, project);
    return { ...info, files, total, skipped };
}

// The owner and every directory are checked again at commit, after staging the bytes.
export function publish(root: string, project: string, id: string, before: string | undefined, body: string) {
    const parts = id.split("/");
    const seed = id === seedId && before === undefined;
    if (!seed && (parts.shift() !== managedDir || managedId(parts.join("/")) !== id)) throw unsafe();
    const target = join(root, id + ".md");
    const parent = dirname(target);
    const stage = join(parent, "." + randomUUID() + ".tmp");
    const verify = (create: boolean) => {
        rootInfo(root, project);
        verifyOwner(root, project);
        let folder = seed ? root : join(root, managedDir);
        for (const part of parts.slice(0, -1)) {
            folder = join(folder, part);
            if (create && !stat(folder)) mkdirSync(folder);
            directory(folder);
            if (stat(join(folder, owner)) || stat(join(folder, ".obsidian")) ||
                stat(join(folder, "project.maha.json"))) throw unsafe();
        }
        if (before === undefined ? stat(target) : !stat(target) || regular(target, limits.note) !== before)
            throw conflict();
    };
    verify(true);
    if (before === body) return;
    const fd = openSync(stage, "wx", 0o600);
    try {
        try {
            writeFileSync(fd, body);
            fsyncSync(fd);
        } finally { closeSync(fd); }
        if (regular(stage, limits.note) !== body) throw conflict();
        verify(false);
        if (before === undefined) linkSync(stage, target);
        else renameSync(stage, target);
    } finally {
        directory(parent);
        if (stat(stage)) unlinkSync(stage);
    }
}

export function seedFile(root: string, project: string, text: string): boolean {
    const seeded = join(root, managedDir, ".seeded");
    const warnings: string[] = [];
    const { files } = loadFiles(root, project, false, warnings);
    if (stat(seeded) || warnings.length || [...files.keys()].some(id => !id.startsWith(managedDir + "/"))) return false;
    publish(root, project, seedId, undefined, text);
    verifyOwner(root, project);
    writeFileSync(seeded, "1\n", { flag: "wx", mode: 0o600 });
    return true;
}
