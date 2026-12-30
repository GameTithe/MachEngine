import { join } from "node:path";
import { AgentError, type RecordValue } from "../../agent/protocol.ts";
import { atomicJson, digest, gitHead, readSmall, type Binding } from "./connection.ts";
import { audit, collectEvidence, describeChanges, systemNotes, type AuditResult, type Evidence } from "./evidence.ts";
import { managedDir, type Note, type Vault } from "./vault.ts";
import { labels } from "./evidence-audit.ts";

const overview = "프로젝트 지도";
const checklist = "05 개발/기획 대조";
const history = "06 변경 이력/개발 이력";
const checks = "05 개발/검증 기록";
const decisions = "05 개발/기술 결정";
const requests = "05 개발/엔진 기능 요청";
// Aggregate notes can quote every task. Only include the individual source notes automatically.
const aggregate = new Set([overview,checklist,requests].map(id => managedDir + "/" + id));
export function automaticReference(id: string) {
    return !aggregate.has(id) && !id.startsWith(managedDir + "/" + history.split("/")[0] + "/");
}
const format = 2;
const eventLabel: Record<string, string> = {
    attach: "프로젝트 연결", create: "프로젝트 생성", save: "장면과 설정 저장", open: "다시 열기",
    build: "플레이어 빌드", play: "플레이 전 저장", profile: "게임 설정", reload: "모듈 교체",
    script: "전투 규칙 변경", gameplay: "플레이어 로직 변경", compose: "AI 제작과 게임 로직 반영",
    asset_reimport: "에셋 다시 가져오기", asset: "에셋 등록", refresh: "외부 변경 불러오기",
    undo: "저장한 변경 취소", redo: "저장한 변경 다시 실행", sync: "저장 상태 재대조",
    watch: "외부 변경 감지", pin: "엔진 버전 변경", tested: "에디터 플레이 검증",
    cli: "CLI 게임 변경", cli_run:"CLI 플레이 검증", cli_build:"CLI 플레이어 빌드",
};
type Snapshot = {
    version: number; id: string; root: string; current: Evidence; commit?: string;
    receipt: string; design: string; status: RecordValue; last: string; outcomes:Record<string,keyof typeof labels>;
};
export type Trigger = {
    event: string; revision: number; verification?: RecordValue; projectHash?: string; parameters?: RecordValue;
};

function clean(text: string, max = 160) {
    return text.replace(/[\u0000-\u001f<>\[\]{}|!#`\\]/g, " ").slice(0, max);
}

function snapshotName(b: Binding) {
    return "state-" + digest(b.root) + ".json";
}

export function cached(store: string, b: Binding) {
    const data = readSmall(join(store, snapshotName(b)), 24 * 1024 * 1024);
    if (!data) return undefined;
    const prev = JSON.parse(data.toString("utf8")) as Snapshot;
    return prev.version === format && prev.id === b.id && prev.root === b.root ? prev : undefined;
}

export function historyEntries(vault: Vault): string[] {
    const note = vault.notes.find(n => n.id === managedDir + "/" + history);
    return note?.generated?.split(/\n(?=## )/).slice(1).map(s => s.trim()).filter(Boolean) ?? [];
}

function summarizeAudit(result: AuditResult, vault:Vault) {
    return { counts: result.counts, truncated: result.truncated, skipped:result.skipped, total: result.items.length,
        items: result.items.map(item => ({
            id: item.id, source:item.source, hash:vault.read(item.source).hash, line:item.line, title: item.title.slice(0, 240),
            status: item.status, reason: item.reason.slice(0, 260),
        })) };
}

export function validateEvidence(b: Binding, current: Evidence, trigger: Trigger) {
    if (current.id !== b.id || current.revision !== trigger.revision ||
        (trigger.projectHash && current.projectHash !== trigger.projectHash))
        throw new AgentError("E_WIKI_STALE", "외부에서 저장 상태가 바뀌었습니다. 프로젝트를 다시 불러와 주세요.");
}

function proof(current: Evidence, trigger: Trigger) {
    const v = trigger.verification;
    if (v?.verified !== true || v.revision !== current.revision || v.project_id !== current.id ||
        !v.submitted_frames || v.software_adapter !== false ||
        v.errors !== 0 || !Number.isSafeInteger(v.submitted_frames) || Number(v.submitted_frames) < 1 ||
        typeof v.run_id !== "string" || !/^[a-z0-9-]{1,96}$/i.test(v.run_id))
        return { id: "", text: "저장 상태 확인. 이 버전의 DX12 실행 검증 기록이 없습니다." };
    const name = typeof v.adapter === "string" ? clean(v.adapter) : "하드웨어";
    return { id: v.run_id, text: `DX12 · ${name} · ${v.submitted_frames}프레임 제출 · 오류 0건 · 실행 ${v.run_id}` };
}

function noteLink(n: Note) {
    if (/[\r\n[\]#|^<>!]/.test(n.id)) return clean(n.title);
    return `[[/${n.id}|${clean(n.title)}]]`;
}

function readingLinks(vault: Vault) {
    return vault.notes.filter(n => !n.managed || n.id.startsWith(managedDir + "/05 개발/메모/"))
        .slice(0, 64).map(n => "- " + noteLink(n)).join("\n");
}

function dashboard(current: Evidence, vault: Vault, result: AuditResult, commit: string | undefined,
    systems: { name: string; body: string }[]) {
    const c = result.counts;
    return [
        "# 프로젝트 지도", "",
        `**${clean(current.name)}** · 저장 r${current.revision} · ${current.entities.length}개 객체 · ${current.modules.length}개 모듈 · ${current.assets.length}개 에셋`,
        "", `기록 시점의 게임 Git ${commit?.slice(0, 12) ?? "커밋 없음"} · 프로젝트 ID ${current.id}`, "",
        "## 기획과 구현", "",
        `[[기획 대조]] · 일치 ${c.match} · 미구현 ${c.missing} · 불일치 ${c.mismatch} · 확인 필요 ${c.review} · 엔진 요청 ${c.engine}${result.truncated ? " · 일부 항목만 집계" : ""}`,
        "", "확인할 조건은 기획서에 작성합니다. 구현 상태와 실행 증거는 따로 관리합니다.", "",
        "## 기획서와 메모", "", readingLinks(vault) || "연결한 폴더에 기획서를 작성하세요.", "",
        "## 게임 구성", "", ...systems.map(n => "- [[" + n.name.split("/").at(-1) + "]]"),
        "", "## 개발 기록", "", "[[개발 이력]] · [[검증 기록]] · [[기술 결정]] · [[엔진 기능 요청]]", "",
        "## 작성 방법", "", "기획서와 각 노트의 개발자 메모는 직접 작성할 수 있습니다. 자동 구역 안의 내용은 편집하지 마세요.",
    ].join("\n");
}

export async function synchronize(vault: Vault, store: string, b: Binding, trigger: Trigger) {
    const current = await collectEvidence(b.project, trigger.parameters);
    validateEvidence(b, current, trigger);
    const prev = cached(store, b);
    const designs = vault.notes.filter(n => !n.managed);
    const design = digest(JSON.stringify([vault.skipped,designs.map(n => [n.id, n.hash]).sort()]));
    const report = audit(current, designs, vault.skipped);
    const systems = systemNotes(current);
    const head = gitHead(b.project);
    const verified = proof(current, trigger);
    const sourceChanged = !prev || prev.current.fingerprint !== current.fingerprint ||
        prev.current.revision !== current.revision;
    const receipt = verified.id;
    const proofChanged = !prev || prev.receipt !== receipt;
    // Committing the Wiki must not immediately dirty the game repository again.
    const changed = sourceChanged || proofChanged || prev?.design !== design;
    const commit = changed ? head : prev?.commit;
    const outcomes: Record<string,keyof typeof labels> = {};
    const moved: string[] = [];
    for (const item of report.items) {
        const id = digest(JSON.stringify([item.id,item.title]));
        outcomes[id] = item.status;
        const old = prev?.outcomes[id];
        if (old && old !== item.status && moved.length < 8)
            moved.push(`${clean(item.title)} · ${labels[old]} → ${labels[item.status]} · ${noteLink(vault.read(item.source))} ${item.line}행`);
    }
    const proposals = report.items.filter(i => i.status === "engine").slice(0, 80);
    const rows = [
        ...systems,
        { name: overview, body: dashboard(current, vault, report, commit, systems) },
        { name: checklist, body: report.markdown },
        { name: checks, body: [
            "# 검증 기록", "", `저장 r${current.revision} · ${verified.text}`, "",
            "실행 검사는 저장된 버전의 구동 근거입니다. 개별 기획의 재미나 연출 품질은 플레이로 확인하세요.", "",
            "[[프로젝트 지도]] · [[개발 이력]] · [[기획 대조]]",
        ].join("\n") },
        { name: decisions, body: [
            "# 기술 결정", "", "결정 이유와 대안은 아래 개발자 메모에 작성하세요. 자동으로 수집한 선택 결과는 [[모듈과 입력]]과 [[개발 이력]]에서 확인할 수 있습니다.",
            "", "[[프로젝트 지도]] · [[엔진 기능 요청]]",
        ].join("\n") },
        { name: requests, body: [
            "# 엔진 기능 요청", "", "게임 개발 중 발견한 엔진 기능 요청입니다. 엔진 소스나 Jira에는 자동 반영되지 않습니다.", "",
            ...proposals.map(item => "- " + clean(item.title, 240) + " · " + noteLink(vault.read(item.source)) + " " + item.line + "행"),
            ...(proposals.length ? [] : ["기획서에 표시한 요청이 없습니다."]),
            "", "[[기획 대조]] · [[기술 결정]] · [[프로젝트 지도]]",
        ].join("\n") },
    ];
    const entries = historyEntries(vault);
    const updated = new Date().toISOString();
    const changes = describeChanges(current, prev?.current);
    if (prev && prev.design !== design) changes.push("기획서 변경을 반영해 수용 조건을 다시 대조했습니다.");
    if (prev && prev.commit !== commit) changes.push("게임 저장소의 HEAD가 " + (commit?.slice(0, 12) ?? "미지정") + "으로 바뀌었습니다.");
    const key = digest(JSON.stringify([current.fingerprint, current.revision, commit, design, receipt]));
    if ((!entries.length || changed) &&
        !entries[0]?.includes("<!-- wiki-state " + key + " -->")) {
        entries.unshift([
            `## ${updated} · r${current.revision} · ${eventLabel[trigger.event] ?? "저장 상태 변경"}`,
            "<!-- wiki-state " + key + " -->",
            ...moved.map(text => "- 기획 대조 · " + text),
            ...changes.slice(0, 24).map(text => "- " + text.slice(0, 480)),
            `- 프로젝트 ${current.projectHash.slice(0, 12)} · Git ${commit?.slice(0, 12) ?? "커밋 없음"}`,
            "- " + verified.text,
            "- [[프로젝트 지도]] · [[기획 대조]] · [[검증 기록]]",
        ].join("\n"));
    }
    const writeHistory = ["# 개발 이력", "", "최근 변경부터 표시합니다. 상세 이력은 게임 저장소와 보관 노트를 확인하세요.", ""];
    let historySize = 0;
    let split = entries.findIndex((entry, i) => (historySize += Buffer.byteLength(entry) + 2) > 120000 || i >= 80);
    if (split < 0) split = entries.length;
    if (split < entries.length) {
        const archive = entries.slice(split).join("\n\n");
        const page = "기록 " + digest(archive).slice(0, 16);
        rows.push({ name: "06 변경 이력/보관/" + page, body: "# " + page + "\n\n[[개발 이력]]\n\n" + archive });
        entries.splice(split);
    }
    const archives = new Set([...vault.notes.map(n => n.id),
        ...rows.map(row => managedDir + "/" + row.name)].filter(id => id.startsWith(managedDir + "/06 변경 이력/보관/")));
    if (archives.size) writeHistory.push([...archives].map(id => "[[" + id + "]]").join(" · "), "");
    rows.push({ name: history, body: writeHistory.join("\n") + entries.join("\n\n") });
    vault.plan(rows.map(row => row.name));
    const before = new Map(vault.notes.map(n => [n.id, n.hash]));
    let writes = 0;
    for (const row of rows) {
        const old = before.get(managedDir + "/" + row.name);
        const note = await vault.write(row.name, row.body, old ?? "");
        if (old !== note.hash) writes++;
    }
    const status: RecordValue = {
        ...summarizeAudit(report,vault), revision: current.revision, name: current.name, notes: vault.notes.length,
        designs: designs.length, git: head ?? "", verified: Boolean(receipt), last: entries[0]?.split("\n")[0].slice(3),
        warnings: vault.warnings.slice(0, 5), updated: writes || !prev ? updated : prev.last, writes,
    };
    const snapshot: Snapshot = { version: format, id: b.id, root: b.root, current, commit, receipt,
        design, status, outcomes, last: String(status.updated) };
    if (writes || !prev || prev.status.git !== status.git || prev.last !== status.updated || key !== digest(JSON.stringify([
        prev.current.fingerprint, prev.current.revision, prev.commit, prev.design, prev.receipt])))
        atomicJson(store, snapshotName(b), snapshot);
    return status;
}
