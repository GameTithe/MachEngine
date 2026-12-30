import { AgentError } from "../../agent/protocol.ts";
import { conflict, hash, tooLarge } from "./vault-fs.ts";

type Region = { raw: string; text: string };
type Parts = { generated: Region; links: Region };
const marker = /<!--\s*\/?machstudio:/gi;
const lf = (text: string) => text.replace(/\r\n?/g, "\n");

function region(project: string, id: string, kind: keyof Parts, text: string) {
    const signature = hash([project, id, kind, text].join("\0"));
    return "<!-- machstudio:" + kind + " " + signature + " -->\n" + text + "\n<!-- /machstudio:" + kind + " -->";
}

// A pasted block from another note or project must not grant write access to this one.
export function parts(project: string, id: string, body: string): Parts | undefined {
    if (body.match(marker)?.length !== 4) return;
    const blocks = [...body.matchAll(/<!-- machstudio:(generated|links) ([a-f0-9]{64}) -->\r?\n([\s\S]*?)\r?\n<!-- \/machstudio:\1 -->/g)];
    if (blocks.length !== 2 || blocks[0][1] !== "generated" || blocks[1][1] !== "links") return;
    const [generated, links] = blocks.map(block => ({ raw: block[0], text: lf(block[3]) }));
    for (const [kind, part] of Object.entries({ generated, links })) {
        if (lf(part.raw) !== region(project, id, kind as keyof Parts, part.text)) return;
    }
    return { generated, links };
}

export function replaceRegion(project: string, id: string, body: string | undefined, kind: keyof Parts, value: string) {
    const text = lf(value);
    if (!text.isWellFormed() || text.includes("\0") || text.search(marker) !== -1)
        throw new AgentError("E_ARGUMENT", "Invalid generated note content");
    const block = region(project, id, kind, text);
    if (body === undefined && kind === "generated")
        return block + "\n\n" + region(project, id, "links", "") + "\n\n## 개발자 메모\n";
    const original = body === undefined ? undefined : parts(project, id, body)?.[kind];
    if (!original || body === undefined) throw conflict();
    if (text === original.text) return body;
    // The suffix is literal Markdown. Never interpret $&, $' or $1 as replacement operators.
    return body.replace(original.raw, () => original.raw.includes("\r\n") ? block.replaceAll("\n", "\r\n") : block);
}

// Search snippets and implicit model context must not expose properties or hidden comments.
// Scan the entire source before taking excerpts, including when a comment crosses a page boundary.
export function visibleText(text: string): string {
    let body = lf(text.replace(/^\uFEFF/,""));
    if (body.startsWith("---\n")) {
        const end = /^(?:---|\.\.\.)[ \t]*$/m.exec(body.slice(4));
        if (!end) return "";
        body = body.slice(4 + end.index + end[0].length).trimStart();
    }
    return body.replace(/<!--[\s\S]*?(?:-->|$)|%%[\s\S]*?(?:%%|$)/g," ");
}

export function metadata(text: string) {
    const aliases: string[] = [];
    const headings: string[] = [];
    const source = lf(text.replace(/^\uFEFF/, ""));
    if (source.startsWith("---\n")) {
        const end = source.indexOf("\n---", 4);
        if (end > 0 && end <= 16384) {
            let items = false;
            for (const line of source.slice(4, end).split("\n")) {
                const match = line.match(/^(alias(?:es)?|title):\s*(.*)$/i);
                const list: RegExpMatchArray | null = items ? line.match(/^\s*-\s+(.*)$/) : null;
                items = Boolean(list || (match && !match[2]));
                const values = list ? [list[1]] : match ? match[2].replace(/^\[|\]$/g, "").split(",") : [];
                for (const item of values) {
                    const alias = item.trim().replace(/^["']|["']$/g, "");
                    if (alias && alias.length <= 160 && aliases.length < 32) aliases.push(alias);
                }
            }
        }
    }
    for (const m of source.matchAll(/^#{1,6}[ \t]+(.{1,160})/gm)) {
        headings.push(m[1].trim());
        if (headings.length >= 64) break;
    }
    return { aliases, headings };
}

export type Link = { name: string; anchor: string; alias: string; table: boolean };
type Rewrite = (link: Link) => string | undefined;

// Ignore examples in fenced code, inline code, HTML and Obsidian comments.
export function mapLinks(text: string, rewrite: Rewrite): string {
    if (!text.includes("[[")) return text;
    let fence = "";
    let comment = "";
    return text.replace(/[^\n\r]+/g, line => {
        const code = !comment && line.match(/^\s*(`{3,}|~{3,})/);
        if (code) {
            if (!fence) fence = code[1];
            else if (code[1].startsWith(fence)) fence = "";
            return line;
        }
        if (fence) return line;
        const table = /^\s*\|/.test(line);
        return line.replace(/<!--|-->|%%|`+[^`\n]*`+|(?<!\\)\[\[([^[\]\r\n]{1,1024})\]\]/g,
            (raw: string, target?: string) => {
                if (comment) {
                    if (raw === comment) comment = "";
                } else if (raw === "<!--" || raw === "%%") {
                    comment = raw === "<!--" ? "-->" : "%%";
                } else if (target) {
                    const [path, ...labels] = target.replace("\\|", "|").split("|");
                    const [name, ...sections] = path.split("#");
                    const anchor = sections.length ? "#" + sections.join("#") : "";
                    if (name.trim()) return rewrite({ name: name.trim(), anchor, alias: labels.join("|"),
                        table: table || target.includes("\\|") }) ?? raw;
                }
                return raw;
            });
    });
}

export function wikiLink(path: string, label: string, anchor = "", table = false) {
    if (/[#[\]\r\n|]/.test(path) || /[[\]\r\n]/.test(label)) throw conflict();
    const target = path + anchor + (table ? "\\|" : "|") + label;
    if (target.length > 1024) throw tooLarge();
    return "[[" + target + "]]";
}
