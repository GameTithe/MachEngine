import type { Evidence } from "./evidence.ts";
import { plain } from "./evidence-notes.ts";

export const labels = { match: "일치", missing: "미구현", mismatch: "불일치", review: "확인 필요", engine: "엔진 기능 요청" };
type Status = keyof typeof labels;
type Check = { status: Status; reason: string };
type Item = Check & { id: string; title: string; source: string; line: number; checked: boolean };
export type AuditResult = { counts: Record<string, number>; items: Item[]; markdown: string; truncated: boolean; skipped: number };

function evaluate(evidence: Evidence, rule?: string): Check {
    const review = (reason: string): Check => ({ status: "review", reason });
    if (rule === undefined) return review("직접 확인할 항목입니다. 체크 표시는 자동 판정에 사용하지 않습니다.");
    if (rule === "engine") return { status: "engine", reason: "기획서에서 엔진 공용 기능으로 지정했습니다." };
    const parsed = /^([a-z][a-zA-Z0-9_.]{0,127})\s*=\s*(.{1,512})$/.exec(rule);
    if (!parsed) return review("대조 조건 형식을 확인하세요.");
    const [, key, literal] = parsed;
    let expected: unknown;
    try { expected = JSON.parse(literal); }
    catch { return review("기대값은 JSON 숫자, 문자열 또는 true와 false로 적어 주세요."); }

    if (["entity", "effect", "module", "asset"].includes(key)) {
        if (key === "effect" && evidence.gameLabels) return review("게임 코드의 효과는 실행 화면에서 확인하세요.");
        if (typeof expected !== "string" || !expected.trim() || expected.length > 256)
            return review("이름이나 식별자를 큰따옴표로 감싸 주세요.");
        if (key === "entity" && !evidence.sceneHash) return review("저장된 장면이 없습니다.");
        const actual = key === "entity" ? evidence.entities.some(e => e.id === expected || e.name === expected)
            : key === "effect" ? evidence.effects.some(e => e.enabled && e.trigger === expected)
                : key === "module" ? evidence.modules.some(m => m.id === expected)
                    : evidence.assets.some(a => a.id === expected);
        if (key === "module" && !actual && !evidence.lockHash) return review("모듈 잠금 파일이 없어 간접 의존성을 확인할 수 없습니다.");
        const where = { entity: "현재 장면", effect: "활성 발동 조건", module: "선택 모듈", asset: "등록 에셋" }[key]!;
        return { status: actual ? "match" : "missing", reason: where + " · " + plain(expected, 64) + (actual ? " 있음" : " 없음") };
    }

    if (evidence.disabled?.includes(key)) return review(plain(key) + "은 현재 비활성 상태입니다.");
    if (!Object.hasOwn(evidence.facts, key)) return review(plain(key) + "의 명시적 저장값이 없습니다.");
    const actual = evidence.facts[key];
    if (typeof expected !== typeof actual || (typeof expected === "number" && !Number.isFinite(expected)))
        return review(plain(key) + "와 기대값의 자료형이 다릅니다.");
    const matches = actual === expected;
    return {
        status: matches ? "match" : "mismatch",
        reason: plain(key) + (evidence.resolved?.includes(key) ? " · 모듈 적용값 " : " · 저장 ") +
            plain(actual, 64) + (matches ? "" : " / 기획 " + plain(expected, 64))
    };
}

// Only an entire, unambiguous field and value count. A sentence containing a number is not proof.
function simpleRule(label: string) {
    if (label.length > 128) return;
    const pair = /^(이동 속도|카메라 거리|공격력|플레이어 체력|적 체력|카메라|렌더링)(?:\s*[:=]\s*|\s+)(.+)$/.exec(label.trim());
    if (!pair) return;
    const [, field, value] = pair;
    if (field === "카메라" || field === "렌더링") {
        const ids = field === "카메라"
            ? new Map([["1인칭","first_person"], ["3인칭","third_person"], ["탑다운","top_down"]])
            : new Map([["툰","toon"], ["PBR","pbr"]]);
        const name = ids.get(value);
        if (!name) return;
        return field === "카메라" ? `bindings.camera.primary = "maha.camera.${name}"` :
            `bindings.render.style = "maha.render.${name}"`;
    }
    const numeric = /^(\d{1,8}(?:\.\d{1,6})?)\s*(m\/s|m)?$/.exec(value);
    if (!numeric) return;
    const unit = field === "이동 속도" ? "m/s" : field === "카메라 거리" ? "m" : undefined;
    if (numeric[2] !== unit) return;
    const key = { "이동 속도":"settings.movement_speed", "카메라 거리":"settings.module_settings.camera_distance",
        "공격력":"settings.combat.rules.damage", "플레이어 체력":"player.health", "적 체력":"enemy.health" }[field];
    if (key) return key + " = " + Number(numeric[1]);
}

function* tasks(body: string) {
    let fence: string | undefined, comment = "", list = false;
    const lines = body.split(/\r\n?|\n/);
    const header = lines[0].trim() === "---" ? lines.findIndex((s,i) => i > 0 && /^(?:---|\.\.\.)\s*$/.test(s)) : -1;
    let line = 0;
    for (const raw of lines) {
        ++line;
        const text = raw.trim();
        if (line <= header+1) continue;
        if (fence) {
            if (text.startsWith(fence) && !text.replaceAll(fence[0], "")) fence = undefined;
            continue;
        }
        if (comment) { if (text.includes(comment)) comment = ""; continue; }
        if (/^( {4}|\t)/.test(raw) && !list) continue;
        if (/^\S/.test(raw)) list = /^(?:[-+*]|\d+[.)])\s+/.test(raw);
        const start = /^(\x60{3,}|~{3,})/.exec(text);
        if (start) { fence = start[1]; continue; }
        if (text.lastIndexOf("<!--") > text.lastIndexOf("-->")) comment = "-->";
        else if ((text.match(/%%/g)?.length ?? 0) % 2) comment = "%%";
        const check = /^(?:[-+*]|\d+[.)])\s+\[([ xX])\]\s+(.+)$/.exec(text);
        if (!check) continue;
        const payload = check[2];
        const marker = payload.indexOf("<!--");
        const title = marker < 0 ? payload : payload.slice(0, marker);
        const tag = marker < 0 ? "" : payload.slice(marker);
        const rule = !tag ? simpleRule(title) : tag.length <= 1024 && !tag.slice(4).includes("<!--") ?
            /^<!--\s*mach:(.*)-->$/.exec(tag)?.[1].trim() : undefined;
        yield { line, title: plain(title, 120) || "제목 없는 항목", checked: check[1] !== " ", rule };
    }
}

function source(id: string): string {
    if (id.length > 140 || !/^[\p{L}\p{N}\p{M} ._()/-]+$/u.test(id) || id.split("/").some(s => !s || s.startsWith(".")))
        return plain(id);
    return "[[" + (id.includes("/") ? "" : "/") + id + "]]";
}

export function audit(current: Evidence, designs: { id: string; title: string; body: string }[], skipped = 0): AuditResult {
    const counts = { match: 0, missing: 0, mismatch: 0, review: 0, engine: 0 };
    const items: Item[] = [];
    let truncated = false;
    outer: for (const design of designs) {
        for (const { line, title, checked, rule } of tasks(design.body)) {
            if (items.length >= 1000) { truncated = true; break outer; }
            const verdict = evaluate(current, rule);
            counts[verdict.status]++;
            items.push({ id: design.id + "#L" + line, title, checked, source: design.id, line, ...verdict });
        }
    }
    const report = ["# 기획 대조", "", "[[프로젝트 지도]] · [[개발 이력]] · [[모듈과 입력]] · [[플레이어와 전투]] · [[장면과 프리팹]] · [[모델과 연출]]", "",
        "원본 체크 상태는 유지합니다. 일치는 저장값 또는 연결이 기획 조건과 같다는 뜻입니다. 실제 플레이와 완성도는 별도 검증이 필요합니다.", "",
        (Object.keys(counts) as Status[]).map(k => labels[k] + " " + counts[k] + "건").join(" · "), "",
    ];
    if (truncated) report.push("기획 항목이 많아 앞 1,000건만 집계했습니다.", "");
    if (skipped) report.push("주의 · 링크, 큰 파일 또는 읽을 수 없는 항목 " + skipped + "개를 제외한 부분 집계입니다.", "");
    if (!items.length) report.push("읽은 기획서에서 체크리스트를 찾지 못했습니다.");
    else {
        report.push("| 항목 | 판정 | 근거 | 기획서 |", "| --- | --- | --- | --- |");
        let budget = 54 << 10;
        for (const [index, item] of items.entries()) {
            const line = "| " + item.title + " | " + labels[item.status] + " | " + item.reason +
                " | " + source(item.source) + " " + item.line + "행 |";
            if ((budget -= Buffer.byteLength(line) + 1) < 0) {
                report.push("", "표에서 생략한 " + (items.length - index) + "건은 wiki_audit 결과에서 확인하세요.");
                break;
            }
            report.push(line);
        }
    }
    return { counts, items, markdown: report.join("\n"), truncated:truncated || skipped>0, skipped };
}
