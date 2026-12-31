import assert from "node:assert/strict";
import { randomUUID } from "node:crypto";
import { appendFileSync, linkSync, lstatSync, mkdirSync, mkdtempSync, readFileSync, realpathSync,
    renameSync, rmSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { basename, dirname, join, relative, resolve } from "node:path";
import { test, type TestContext } from "node:test";
import { gitHead } from "./wiki/connection.ts";
import { managedDir, openVault } from "./wiki/vault.ts";

const scope = { code: "E_WIKI_SCOPE" };
const conflict = { code: "E_WIKI_CONFLICT" };
const unknown = { code: "E_WIKI_NOTE" };
const read = (path: string) => readFileSync(path, "utf8");
function folder(parent: string, ...parts: string[]) {
    const path = join(parent, ...parts);
    mkdirSync(path, { recursive: true });
    return path;
}
function fixture(t: TestContext) {
    const base = realpathSync.native(folder(resolve(import.meta.dirname, "../.."), "out"));
    const tmp = mkdtempSync(join(base, "wiki-vault-"));
    t.after(() => {
        assert.equal(dirname(tmp), base);
        assert.ok(basename(tmp).startsWith("wiki-vault-"));
        assert.equal(realpathSync.native(tmp), tmp);
        rmSync(tmp, { recursive: true });
    });
    const vault = folder(tmp, "테스트 볼트");
    folder(vault, ".obsidian");
    return { tmp, vault, root: folder(vault, "Projects", "달의 기사"), project: randomUUID() };
}

test("linked HEAD requires reciprocal local pointers and rejects unrelated or redirected metadata", t => {
    const { tmp, root } = fixture(t);
    const marker = join(root, ".git");
    const repo = folder(tmp, "기준 게임");
    const common = folder(repo, ".git");
    const admin = folder(common, "worktrees", "편집");
    const head = "a".repeat(40);
    const pointTo = (path: string) => writeFileSync(marker, "gitdir: " + relative(root, path) + "\n");
    pointTo(admin);
    writeFileSync(join(admin, "HEAD"), head + "\n");
    writeFileSync(join(admin, "commondir"), "../..\n");
    writeFileSync(join(admin, "gitdir"), join(tmp, ".git"));
    assert.equal(gitHead(root), undefined);
    writeFileSync(join(admin, "gitdir"), relative(admin, marker) + "\n");
    assert.equal(gitHead(root), head);
    writeFileSync(join(admin, "commondir"), tmp);
    assert.equal(gitHead(root), undefined);
    writeFileSync(join(admin, "commondir"), "../..");
    writeFileSync(join(admin, "gitdir"), marker);
    const alias = join(tmp, "alias");
    symlinkSync(repo, alias, "junction");
    pointTo(join(alias, ".git", "worktrees", "편집"));
    assert.equal(gitHead(root), undefined);
    pointTo(admin);
    writeFileSync(join(admin, "HEAD"), "ref: refs/heads/../../outside");
    writeFileSync(join(common, "outside"), head);
    assert.equal(gitHead(root), undefined);
    writeFileSync(marker, "gitdir: " + "x".repeat(8193));
    assert.equal(gitHead(root), undefined);
});

test("a new game's editable design is seeded once and linked to its generated map", async t => {
    const { root, project } = fixture(t);
    await assert.rejects(openVault(root, project), scope);
    const wiki = await openVault(root, project, true);
    await wiki.seed();
    const id = "01 기획서/게임 기획";
    const design = wiki.read(id);
    assert.equal(design.managed, false);
    assert.match(design.body, /## 수용 조건\n$/);
    assert.doesNotMatch(design.body, /- \[[ x]\]/);
    assert.ok(design.body.includes("[[Projects/달의 기사/MachStudio/프로젝트 지도|프로젝트 지도]]"));
    const map = await wiki.write("프로젝트 지도", "# 프로젝트 지도\n[[게임 기획]]");
    assert.equal(wiki.graph(map.id).edges.length, 2);
    const path = join(root, id + ".md");
    appendFileSync(path, "한 번 더 공격하면 처치\n");
    const again = await openVault(root, project, true);
    await again.seed();
    assert.ok(read(path).endsWith("한 번 더 공격하면 처치\n"));
    await assert.rejects(again.link(id, map.id, again.read(id).hash), conflict);
    unlinkSync(path);
    const next = await openVault(root, project);
    await next.seed();
    assert.throws(() => next.read(id), unknown);
});

test("Project/Wiki can be opened in Obsidian as a private vault with its own settings", async t => {
    const { tmp, project } = fixture(t);
    const game = folder(tmp, "Game");
    const root = folder(game, "Wiki");
    const manifest = join(game, "project.maha.json");
    writeFileSync(manifest, JSON.stringify({ project_id: project }));
    await assert.rejects(openVault(root, randomUUID(), true), scope);
    await assert.rejects(openVault(folder(game, "Assets"), project, true), scope);
    const wiki = await openVault(root, project, true);
    await wiki.seed();
    const map = await wiki.write("프로젝트 지도", "# 지도\n[[게임 기획]]");
    writeFileSync(join(folder(root, ".obsidian"), "비공개.md"), "읽지 마세요.");
    const connected = await openVault(root, project);
    assert.equal(connected.notes.length, 2);
    assert.equal(connected.search("비공개").length, 0);
    assert.equal((await connected.write("프로젝트 지도", "# 지도\n[[게임 기획]]")).hash, map.hash);
    assert.equal(connected.graph(map.id).edges.length, 2);
    const other = folder(game, "another");
    folder(other, ".obsidian");
    await assert.rejects(openVault(other, project, true), scope);
    writeFileSync(manifest, JSON.stringify({ project_id: randomUUID() }));
    await assert.rejects(openVault(root, project), scope);
    await assert.rejects(connected.write("지도", "변경"), scope);
});

test("Korean search, aliases, graph backlinks and partial context stay in this game", async t => {
    const { root, project, vault } = fixture(t);
    const notes = folder(root, "전투 기획");
    writeFileSync(join(notes, "게임 전투.md"),
        "---\naliases: [배틀, 'Battle']\n---\n# 설계\n[[구르기#재사용|회피]] [[체력]]\n`[[숨김]]`\n" +
        "```md\n[[숨김]]\n```\n<!-- [[숨김]] -->\n%% [[숨김]] %%\n[[Projects/다른 게임/숨김]]");
    writeFileSync(join(notes, "구르기.md"), "---\naliases:\n  - 회피\n---\n## 재사용 시간\n스태미나를 20 소모합니다.\n[[자원]]");
    writeFileSync(join(root, "자원.md"), "# 자원\n[[체력]]");
    writeFileSync(join(root, "체력.md"), "# 체력\n");
    writeFileSync(join(root, "숨김.md"), "코드 예시에만 있는 노트");
    writeFileSync(join(vault, "다른 게임.md"), "화면에 나오면 안 되는 내용");
    writeFileSync(join(root, ".비밀.md"), "외부 공개 금지");
    writeFileSync(join(folder(root, ".git"), "비공개.md"), "외부 공개 금지");
    const wiki = await openVault(root, project, true);
    await wiki.seed();
    assert.equal(wiki.notes.length, 5);
    assert.equal(wiki.search("외부 공개").length, 0);
    assert.equal(wiki.search("나오면 안 되는").length, 0);
    assert.equal(wiki.search("battle")[0].id, "전투 기획/게임 전투");
    assert.equal(wiki.search("회피")[0].id, "전투 기획/구르기");
    assert.equal(wiki.search("구르기를 수정해줘")[0].id, "전투 기획/구르기");
    assert.equal(wiki.search("스태미나를")[0].id, "전투 기획/구르기");
    assert.ok(wiki.search("재사용 시간")[0].snippet.includes("20 소모"));
    assert.ok(wiki.search("스태미나를").some(n => n.id === "자원" && n.score === 1));
    const target = "전투 기획/게임 전투";
    assert.deepEqual(wiki.graph(target, 0).edges, []);
    assert.equal(wiki.graph(target).edges.length, 2);
    assert.equal(wiki.graph(target, 2).nodes.length, 4);
    assert.ok(wiki.graph("체력").edges.some(e => e.from === target && e.to === "체력"));
    const map = await wiki.write("프로젝트 지도", "# 지도\n[[배틀]]\n[[회피]]");
    assert.equal(wiki.graph(map.id).nodes.length, 3);
    assert.throws(() => wiki.graph(map.id, 5), { code: "E_ARGUMENT" });
    assert.throws(() => wiki.search("", 33), { code: "E_ARGUMENT" });
    assert.throws(() => wiki.read("../다른 게임"), unknown);
});

test("planned note names and explicit paths resolve before their targets exist", async t => {
    const { root, project } = fixture(t);
    writeFileSync(join(root, "전투.md"), "수동");
    const wiki = await openVault(root, project, true);
    await wiki.write("05 개발/메모/전투", "# 이름이 같은 개발 메모");
    wiki.plan(["지도", "02 시스템/전투"]);
    const markdown = "# 지도\n[[전투]]\n| [[/전투#기획|설명]] |\n`[[전투]]`";
    const first = await wiki.write("지도", markdown, "");
    assert.ok(first.generated!.includes("[[Projects/달의 기사/MachStudio/02 시스템/전투|전투]]"));
    assert.ok(first.generated!.includes("[[Projects/달의 기사/전투#기획\\|설명]]"));
    assert.ok(first.generated!.endsWith("`[[전투]]`"));
    await wiki.write("02 시스템/전투", "# 전투\n[[지도]]");
    assert.equal(wiki.graph(first.id).edges.length, 3);
    assert.equal(wiki.read("전투").body, "수동");
    assert.equal(wiki.search("달의 기사").length, 0);
    assert.throws(() => wiki.plan(["전투", "전투"]), conflict);
    await wiki.write("05 개발/메모/MachEngine", "# 엔진 메모\n[[전투]]");
    const second = await openVault(root, project);
    const sameTitle = await second.write("05 개발/메모/전투", "# 메모\n[[전투]]");
    assert.ok(sameTitle.generated!.includes("[[Projects/달의 기사/MachStudio/02 시스템/전투|전투]]"));
    const path = join(root, first.id + ".md");
    const time = lstatSync(path, { bigint: true }).mtimeNs;
    assert.equal((await wiki.write("지도", markdown)).hash, first.hash);
    assert.equal((await wiki.write("지도", first.generated!)).hash, first.hash);
    assert.equal(lstatSync(path, { bigint: true }).mtimeNs, time);
});

test("manual regions survive writes, links and UTF-8 BOM plus CRLF normalization", async t => {
    const { tmp, project } = fixture(t);
    const root = folder(tmp, "Local", "Wiki");
    writeFileSync(join(root, "설계.md"), "수동 기획");
    const before = await openVault(root, project, true);
    const entry = await before.write("개발/기록", "# 기록\n일반 내용");
    const path = join(root, entry.id + ".md");
    const prefix = "\uFEFF---\r\n설명: 수동\r\n---\r\n";
    const suffix = "\r\n개인 메모 $& $' $1\r\n";
    writeFileSync(path, prefix + read(path).replaceAll("\n", "\r\n") + suffix);
    const wiki = await openVault(root, project);
    const old = wiki.read(entry.id);
    const updated = await wiki.link(entry.id, "설계", old.hash);
    assert.equal(wiki.graph("설계").edges.length, 1);
    assert.equal((await wiki.link(entry.id, "설계", updated.hash)).hash, updated.hash);
    const after = await wiki.write("개발/기록", "# 기록\n$& $' $1", updated.hash);
    assert.equal(after.body, read(path));
    assert.ok(after.body.startsWith(prefix));
    assert.ok(after.body.endsWith(suffix));
    assert.ok(after.body.includes("# 기록\r\n$& $' $1"));
    assert.ok(after.body.includes("[[../../설계|설계]]"));
    assert.equal(wiki.graph("설계").edges.length, 1);
    assert.equal((await openVault(root, project)).read(entry.id).hash, after.hash);
});

test("concurrent edits, modified automatic blocks, renamed copies and occupied filenames are never overwritten", async t => {
    const { root, project } = fixture(t);
    const first = await openVault(root, project, true);
    const second = await openVault(root, project);
    const note = await first.write("전투", "# 전투\n직접 입력하지 마세요.", "");
    await assert.rejects(second.write("전투", "경쟁", ""), conflict);
    await assert.rejects(first.write("전투", "재생성", ""), conflict);
    const path = join(root, note.id + ".md");
    const stale = await openVault(root, project);
    await first.write("전투", "# 전투\n변경 1", note.hash);
    await assert.rejects(first.write("전투", "변경 2", note.hash), conflict);
    await assert.rejects(stale.write("전투", "변경 3", note.hash), conflict);
    await assert.rejects(stale.write("전투", "변경 4"), conflict);
    writeFileSync(join(root, managedDir, "복사본.md"), read(path));
    writeFileSync(join(root, managedDir, "기획.md"), "사람의 글");
    const manual = read(path).replace("변경 1", "사람의 변경");
    writeFileSync(path, manual);
    const reopened = await openVault(root, project);
    assert.equal(reopened.read(note.id).managed, false);
    assert.throws(() => reopened.plan(["기록", "전투"]), conflict);
    for (const name of ["전투", "복사본", "기획"]) await assert.rejects(reopened.write(name, "덮기"), conflict);
    assert.equal(read(path), manual);
    assert.equal(read(join(root, managedDir, "기획.md")), "사람의 글");
});

test("rejects whole vault, engine, foreign owner, nested project and unowned MachStudio folders", async t => {
    const { tmp, root, project, vault } = fixture(t);
    for (const path of [vault, dirname(root), "relative"]) await assert.rejects(openVault(path, project, true), scope);
    for (const name of ["MachEngine.md", "project.maha.json"]) {
        const path = folder(tmp, "sibling-" + name);
        writeFileSync(join(path, name), "...");
        await assert.rejects(openVault(path, project, true), scope);
    }
    const occupied = folder(tmp, "occupied");
    folder(occupied, managedDir);
    await assert.rejects(openVault(occupied, project, true));
    const nested = folder(root, "Next", "One");
    await openVault(nested, project, true);
    await assert.rejects(openVault(nested, randomUUID(), true), scope);
    await assert.rejects(openVault(root, randomUUID(), true), scope);
    await assert.rejects(openVault(folder(nested, "sub"), project, true), scope);
    const moved = await openVault(folder(tmp, "stale"), project, true);
    writeFileSync(join(moved.root, managedDir, ".owner.json"), JSON.stringify({ version: 1, project_id: randomUUID() }));
    await assert.rejects(moved.write("침범", "중지"), scope);
});

test("symlink escapes, directory swaps, hard links and path injections are blocked", async t => {
    const { tmp, root, project } = fixture(t);
    const external = folder(tmp, "outside");
    const externalNote = join(external, "외부.md");
    writeFileSync(externalNote, "비공개 원문");
    const alias = join(tmp, "가짜 루트");
    symlinkSync(root, alias, "junction");
    await assert.rejects(openVault(alias, project, true), scope);
    symlinkSync(external, join(root, "간접"), "junction");
    linkSync(externalNote, join(root, "복제.md"));
    const wiki = await openVault(root, project, true);
    assert.equal(wiki.notes.length, 0);
    assert.ok(wiki.warnings.length);
    for (const path of ["../기획", "/탈출", "A//B", "D:\\escape", ".git/숨김", "문서:stream", "폴더/.. /x",
        "기획.md", "AUX", "LPT1.txt", "name.", "a\u0000", "기획[[링크]]", "잘못#이름", "x".repeat(513)]) {
        await assert.rejects(wiki.write(path, "시도"), scope);
    }
    await assert.rejects(wiki.write("이름", "<!-- machstudio:generated -->"), { code: "E_ARGUMENT" });
    const note = await wiki.write("개발/외부", "# 원본");
    const dir = join(root, managedDir, "개발");
    renameSync(dir, dir + "-before");
    symlinkSync(external, dir, "junction");
    await assert.rejects(wiki.write("개발/외부", "탈출", note.hash), scope);
    linkSync(externalNote, join(root, managedDir, "공격.md"));
    await assert.rejects(wiki.write("공격", "탈출"), conflict);
    assert.equal(read(externalNote), "비공개 원문");
});

test("graph expansion, cycles, ambiguous titles and excessive generated links have explicit bounds", async t => {
    const { root, project } = fixture(t);
    const ids = Array.from({ length: 130 }, (_, i) => "장면" + i);
    for (const id of ids) writeFileSync(join(root, id + ".md"), "[[전체]]");
    for (const name of ["A", "B"]) writeFileSync(join(folder(root, name), "사냥.md"), "# 사냥");
    writeFileSync(join(root, "전체.md"), ids.map(id => "[[" + id + "]]").join("\n"));
    writeFileSync(join(root, "별칭.md"), "[[사냥]] [[B/사냥]]");
    const wiki = await openVault(root, project, true);
    const graph = wiki.graph("전체", 4);
    assert.equal(graph.truncated, true);
    assert.equal(graph.nodes.length, 128);
    assert.equal(graph.edges.length, 254);
    assert.deepEqual(wiki.graph("별칭").edges, [{ from: "별칭", to: "B/사냥" }]);
    assert.equal(wiki.search("", 32).length, 32);
    await assert.rejects(wiki.write("과도한 요청", "[[전체]]".repeat(20000)), { code: "E_WIKI_LIMIT" });
});

test("bounded loading and search snippets exclude oversize, malformed UTF-8 and marker internals", async t => {
    const { root, project } = fixture(t);
    const large = "x".repeat(512 * 1024 + 1);
    writeFileSync(join(root, "큼.md"), large);
    writeFileSync(join(root, "잘못.md"), Buffer.from([0xff, 0xff]));
    const wiki = await openVault(root, project, true);
    assert.equal(wiki.notes.length, 0);
    assert.ok(wiki.warnings.length);
    await assert.rejects(wiki.write("큼", large), { code: "E_WIKI_LIMIT" });
    await wiki.write("기록", "# 기록\n" + "🐈".repeat(3200) + "발견" + "🐈".repeat(1200));
    const text = wiki.search("발견")[0].snippet;
    assert.ok(text.includes("발견") && text.length <= 232 && text.isWellFormed());
    assert.ok(!wiki.search("기록")[0].snippet.includes("machstudio:"));
});
