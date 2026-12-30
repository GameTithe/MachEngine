import { AgentError, hashString, object, type RecordValue } from "../../agent/protocol.ts";
import type { Studio } from "../client.ts";
import { guard, type Guard } from "../commands.ts";

export async function consultWiki(studio:Studio, state:RecordValue, query:string, signal?:AbortSignal) {
    if (!object(state.wiki) || !(state.wiki.share === true || state.wiki.checking === true)) return;
    const request = {op:"wiki" as const, query:{op:"context", query}, ...guard(state)};
    const project = state.project_id;
    const read = async (s?:AbortSignal) => {
        const result = await studio(request,s);
        if (!hashString(result.digest) || result.project !== project || result.revision !== request.expected_revision)
            throw new AgentError("E_WIKI_STALE", "게임과 기획서의 연결을 확인하세요.");
        return result;
    };
    try {
        const reference = await read(signal);
        const digest = reference.digest;
        const recheck = async (next?:AbortSignal) => {
            if ((await read(next)).digest !== digest)
                throw new AgentError("E_WIKI_STALE","기획서나 게임이 변경됐습니다. 최신 내용을 확인하고 다시 요청하세요.");
        };
        return {reference,recheck};
    } catch (e) {
        if (!(e instanceof AgentError && state.wiki.checking && ["E_WIKI_OFF","E_WIKI_PRIVATE"].includes(e.code))) throw e;
    }
}

// A client that only reads studio_state still receives design context. Never grant access from MCP.
export function withProjectNotes(studio:Studio):Studio {
    let previous: (Guard & { recheck?:(s?:AbortSignal) => Promise<void>; blocked?:boolean }) | undefined;
    const independent = new Set(["panel","select","tool","grid","snap","focus","camera","reset_view","refresh",
        "stop","pause","resume","step","cancel_job","open_project"]);
    const stale = () => new AgentError("E_WIKI_STALE","studio_state로 현재 기획 문서를 다시 읽고 변경을 요청하세요.");
    return async (request,signal) => {
        if (request.op === "state") {
            previous = undefined;
            const state = await studio(request, signal);
            previous = guard(state);
            if (!object(state.wiki)) return state;
            try {
                const scope = await consultWiki(studio,state,"게임 개요 핵심 루프 프로젝트 지도 기획",signal);
                if (!scope) return state;
                previous = { ...guard(state), recheck:scope.recheck };
                return { ...state, wiki_context:scope.reference };
            } catch (e) {
                if (!(e instanceof AgentError) || signal?.aborted) throw e;
                // Keep the editor observable if the user needs to repair the connection.
                previous = {...guard(state),blocked:true};
                return { ...state, wiki:{...state.wiki, context_error:e.code} };
            }
        }
        if (request.op === "action" && !independent.has(String(request.command.op))) {
            if (!previous || previous.expected_context !== request.expected_context ||
                previous.expected_revision !== request.expected_revision) {
                const state = await studio({op:"state"},signal);
                if (object(state.wiki) && (state.wiki.share === true || state.wiki.checking === true)) throw stale();
            } else {
                if (previous.blocked) throw stale();
                await previous.recheck?.(signal);
            }
        }
        return studio(request,signal);
    };
}
