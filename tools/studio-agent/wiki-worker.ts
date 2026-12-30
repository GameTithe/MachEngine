import { readFileSync } from "node:fs";
import { AgentError } from "../agent/protocol.ts";
import { handleWiki } from "./wiki/service.ts";

try {
    const data = readFileSync(0, "utf8");
    if (data.length > 128 * 1024) throw new AgentError("E_ARGUMENT", "Wiki 요청이 너무 큽니다.");
    const result = await handleWiki(JSON.parse(data));
    process.stdout.write(JSON.stringify({ ok: true, result }, (_,value) =>
        typeof value === "string" ? value.toWellFormed() : value) + "\n");
} catch (error) {
    const detail = error instanceof AgentError ? { code: error.code, message: error.message.slice(0, 512) }
        : { code: "E_WIKI_IO", message: "프로젝트 Wiki 파일과 폴더 접근 권한을 확인하고 다시 시도하세요." };
    process.stdout.write(JSON.stringify({ ok: false, error: detail }) + "\n");
    process.exitCode = 1;
}
