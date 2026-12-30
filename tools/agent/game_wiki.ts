import { readBinding, storePath } from "../studio-agent/wiki/connection.ts";
import { handleWiki } from "../studio-agent/wiki/service.ts";
import { AgentError, hashString, object, type Profile, type RecordValue } from "./protocol.ts";
import type { Snapshot } from "./native.ts";

// The standalone CLI has no editor pipe. Reuse the same local grants, evidence and document guards.
export function gameWiki(project: string, profile: Profile, baseline: Snapshot, prompt: string) {
    const id = profile.project_id;
    if (typeof id !== "string" || !readBinding(storePath(project,id),project,id)?.share) return;
    return async (fields?: unknown) => {
        const parameters: RecordValue = {};
        if (object(fields)) for (const [key, field] of Object.entries(fields))
            if (object(field)) parameters[key] = field.enabled === false ? null : field.value;
        const read = () => handleWiki({
            project, id, trigger:{event:"request", revision:baseline.revision, projectHash:baseline.sha256, parameters},
            action:{op:"request", query:{op:"context",query:prompt}},
        });
        const context = await read();
        if (!hashString(context.digest) || context.revision !== baseline.revision || context.project !== id)
            throw new AgentError("E_WIKI_STALE","Project Wiki does not match the active game");
        return {
            context, async recheck() {
                if ((await read()).digest !== context.digest)
                    throw new AgentError("E_WIKI_STALE","Game notes changed during the request");
            },
        };
    };
}
