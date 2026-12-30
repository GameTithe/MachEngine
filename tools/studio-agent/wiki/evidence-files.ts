import { createHash } from "node:crypto";
import { constants } from "node:fs";
import { lstat, open, opendir, realpath } from "node:fs/promises";
import { isAbsolute, join, relative, resolve } from "node:path";
import { AgentError, object, type RecordValue } from "../../agent/protocol.ts";

export const sha = (data: string | Buffer) => createHash("sha256").update(data).digest("hex");

export function expectEvidence(condition: unknown, message: string): asserts condition {
    if (!condition) throw new AgentError("E_WIKI_EVIDENCE", message);
}

function changed(): never {
    throw new AgentError("E_WIKI_BUSY", "저장 중인 프로젝트입니다. 저장이 끝나면 다시 동기화하세요.");
}

const absent = (e: unknown) => object(e) && e.code === "ENOENT";

async function local(path: string, directory = false) {
    const stat = await lstat(path, { bigint: true }).catch(e => { if (!absent(e)) throw e; });
    if (!stat) return;
    expectEvidence((directory ? stat.isDirectory() : stat.isFile() && stat.nlink === 1n)
        && !stat.isSymbolicLink() && !relative(path, await realpath(path)), "프로젝트 내부의 일반 파일과 폴더만 읽을 수 있습니다.");
    return stat;
}

// Studio may publish while the separate Wiki worker is inspecting the project.
// Never mix pre-commit files with a new revision or read from a pending journal.
export async function evidenceFiles(projectRoot: string) {
    const root = resolve(projectRoot);
    expectEvidence(!root.startsWith("\\\\") && await local(root, true), "로컬 프로젝트 폴더가 필요합니다.");
    const journal = join(root, ".maha");
    await local(journal, true);
    if (await local(join(journal, "pending.json"))) changed();

    let budget = 96 << 20;
    const checks: (() => Promise<void>)[] = [];
    async function inspect(path: string, directory = false) {
        const before = await local(path, directory);
        checks.push(async () => {
            const after = await local(path, directory);
            if (after?.ino !== before?.ino || after?.dev !== before?.dev || after?.size !== before?.size
                || after?.ctimeNs !== before?.ctimeNs || after?.mtimeNs !== before?.mtimeNs) changed();
        });
        return before;
    }
    async function json(file: string, limit: number, optional = false) {
        expectEvidence(!isAbsolute(file) && !file.includes(":") && !file.split(/[\\/]/).includes(".."),
            "프로젝트 상대 경로를 확인하세요.");
        const path = join(root, file);
        const before = await inspect(path);
        if (!before && optional) return;
        expectEvidence(before, "필수 프로젝트 파일을 찾지 못했습니다.");
        const size = Number(before.size);
        budget -= size;
        expectEvidence(size <= limit && budget >= 0, "위키가 읽을 수 있는 프로젝트 기록 크기를 초과했습니다.");
        const handle = await open(path, constants.O_RDONLY | (constants.O_NOFOLLOW ?? 0));
        try {
            const opened = await handle.stat({ bigint: true });
            if (!opened.isFile() || opened.nlink !== 1n || opened.dev !== before.dev || opened.ino !== before.ino
                || opened.size !== before.size || relative(path, await realpath(path))) changed();
            const data = Buffer.alloc(size + 1);
            let offset = 0;
            while (offset < data.length) {
                const { bytesRead } = await handle.read(data, offset, data.length - offset, offset);
                if (!bytesRead) break;
                offset += bytesRead;
            }
            if (offset !== size) changed();
            const bytes = data.subarray(0, offset);
            const value: unknown = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes));
            expectEvidence(object(value), "프로젝트 기록이 올바른 JSON 객체가 아닙니다.");
            return { value, hash: sha(bytes) };
        } finally {
            await handle.close();
        }
    }
    async function records() {
        const dir = join(journal, "assets", "records");
        await local(join(journal, "assets"), true);
        if (!await inspect(dir, true)) return [];
        const files: string[] = [];
        let entries = 0;
        for await (const entry of await opendir(dir)) {
            expectEvidence(++entries <= 8192, "AssetDB의 파일이 너무 많습니다.");
            if (!entry.name.endsWith(".json")) continue;
            expectEvidence(/^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\.json$/.test(entry.name),
                "AssetDB에 잘못된 에셋 파일명이 있습니다.");
            files.push(entry.name);
            expectEvidence(files.length <= 4096, "AssetDB가 4,096개를 초과해 현황을 집계하지 못했습니다.");
        }
        const records: { value: RecordValue; hash: string }[] = [];
        for (const name of files.sort()) {
            const record = (await json(join(".maha", "assets", "records", name), 64 << 10))!;
            expectEvidence(record.value.asset_id === name.slice(0, -5), "AssetDB의 파일명과 에셋 ID가 다릅니다.");
            records.push(record);
        }
        return records;
    }
    return {
        json, records,
        async finish() {
            for (const check of checks.reverse()) await check();
            if (await local(join(journal, "pending.json"))) changed();
        },
    };
}
