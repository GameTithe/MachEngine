"""Single-use AetherFX MCP session. Only the reviewed graph leaves its temporary directory."""
from pathlib import Path
import sys

from aetherfx import Client
from aetherfx.jsonrpc import AetherError, TransportError
from aetherfx.mcp_server import AetherMCPServer
import anyio
from mcp import types

from author_tools import TOOLS
from effect import locked_data, profile
from registry import MAX_EFFECT, encoded, number, parse, read

COMPILE = {"inspect_graph", "inspect_node", "inspect_statistics", "evaluate_effect",
           "simulate", "render_preview", "render_frame", "save_effect"}


PREVIEW = {"ground_plane": False, "grid": False, "background": [0, 0, 0, 1]}


class AuthorSession(AetherMCPServer):
    reviewed = None

    def __init__(self, client):
        super().__init__(client)
        self.locks = parse(read(Path("locks.json"))) if Path("locks.json").is_file() else []
        self.pinned = None

    def build_server(self):
        server = super().build_server()
        server.instructions = (
            "Build a layered MachEngine effect. load_effect uses only the attached input.json. "
            "Inspect diagnostics, call render_preview and look at the time sequence, iterate, "
            "then save_effect to candidate.json. Paths are fixed to this temporary session."
        )
        return server

    def tool_definitions(self, refresh=False):
        return [tool for tool in super().tool_definitions(refresh) if tool.name in TOOLS]

    async def call_tool(self, name, arguments=None):
        args = dict(arguments or {})
        try:
            if name not in TOOLS:
                raise ValueError("Use only the listed AetherFX authoring tools.")
            # Report only allowlisted tool names, never prompts or tool arguments.
            try:
                Path("activity.txt").write_text(name, encoding="ascii")
            except OSError:
                pass
            args.pop("effect_id", None)
            args.pop("fixed_dt", None)
            if name == "create_effect":
                if args.get("template", "empty") != "empty":
                    raise ValueError("Use load_effect(path='input.json') or an empty effect.")
            if name == "load_effect":
                if not Path("input.json").is_file():
                    raise ValueError("No source was attached. Start with create_effect.")
                args = {"path": "input.json"}
            if name in COMPILE:
                doc = self.client.call("get_effect_json")
                profile(doc, editing=name.startswith("inspect"))
                if len(encoded(doc)) > MAX_EFFECT:
                    raise ValueError("Use a smaller graph, no more than 4 MiB.")
            if name in ("render_frame", "evaluate_effect", "simulate"):
                if not number(args.get("time", 0), 0, 120):
                    raise ValueError("Use a time in [0, 120].")
                args = {k: args[k] for k in ("time", "camera") if k in args}
                if name == "render_frame":
                    args.update(path="frame.png", width=480, height=300, settings=PREVIEW)
            elif name == "render_preview":
                timeline = self.client.call("get_timeline")
                args = dict(fps=min(60, 24 / timeline["wall_duration"]), width=288, height=180,
                            contact_sheet=True, out_dir="frames", video=False, settings=PREVIEW)
            elif name == "save_effect":
                if self.reviewed != doc:
                    raise ValueError("Run render_preview and check the current graph before saving.")
                if self.locks and self.pinned != locked_data(doc, self.locks):
                    raise ValueError("A locked layer or a shared resource changed. Use undo, then review again.")
                args = {"path": "candidate.json"}
            result = await super().call_tool(name, args)
            if name in ("render_frame", "render_preview"):
                # Codex prefers structured output over image content when both are present.
                result.structured_content = None
            if name == "load_effect" and not result.is_error and self.locks:
                self.pinned = locked_data(self.client.call("get_effect_json"), self.locks)
            if name == "render_preview" and not result.is_error and any(c.type == "image" for c in result.content):
                self.reviewed = doc
            return result
        except (ValueError, AetherError, TransportError, OSError) as error:
            return types.CallToolResult(content=[types.TextContent(type="text", text=str(error)[:400])],
                                        is_error=True)


if __name__ == "__main__":
    with Client(binary=sys.argv[1], output_dir=".") as client:
        anyio.run(AuthorSession(client).run_stdio)
