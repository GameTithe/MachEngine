"""Offline smoke test for an installed AetherFX toolchain."""

import asyncio
import base64
import ctypes
import logging
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import tkinter

import av
from aetherfx.studio.server import StudioConfig, create_app
from mcp import ClientSession, StdioServerParameters, stdio_client
from PIL import Image
from starlette.testclient import TestClient


async def check(root: Path, work: Path):
    binary = root / "build/bin/aetherfx.exe"
    runtime = ctypes.CDLL(str(root / "build/src/capi/libaetherfx.dll"))
    if runtime.aetherfx_abi_version() != 1:
        raise RuntimeError("Expected AetherFX C ABI version 1")
    app = create_app(StudioConfig(output_dir=work, binary=str(binary), generator="none"))
    with TestClient(app, base_url="http://127.0.0.1") as client:
        if not client.get("/api/status").json()["engine"]["ok"]:
            raise RuntimeError("Studio cannot connect to the AetherFX engine")

    server = StdioServerParameters(
        command=str(root / ".venv/Scripts/aetherfx-mcp.exe"),
        args=["--binary", str(binary)],
        env={"PYTHONUTF8": "1"},
        cwd=work,
    )
    # The server can advertise fallback tools even without a working native binary.
    async with stdio_client(server) as streams, ClientSession(*streams) as session:
        await session.initialize()
        tools = await session.list_tools()
        image = work / "타격 효과.png"
        effect = work / "타격 효과.json"
        example = root / "examples/effects/fire_aoe.json"
        for name, args in [
            ("load_effect", {"path": str(example)}),
            ("save_effect", {"path": str(effect)}),
            ("load_effect", {"path": str(effect)}),
            ("render_frame", {"time": 0.72, "width": 192, "height": 192, "path": str(image)}),
        ]:
            result = await session.call_tool(name, args)
            if result.is_error:
                raise RuntimeError(f"{name}: {result.content}")
        png = next(block.data for block in result.content if block.type == "image")
        if base64.b64decode(png) != image.read_bytes():
            raise RuntimeError("Mismatch between MCP image and AetherFX output")
        with Image.open(image) as frame:
            if frame.size != (192, 192) or not any(hi > lo for lo, hi in frame.convert("RGB").getextrema()):
                raise RuntimeError("Empty AetherFX frame")
        print(f"AetherFX ABI 1, PyAV {av.__version__}, Tk {tkinter.TkVersion}, "
              f"Studio, {len(tools.tools)} MCP tools, UTF-8 roundtrip and PNG rendering OK")


if __name__ == "__main__":
    logging.basicConfig(level=logging.ERROR)
    with TemporaryDirectory(prefix="AetherFX ") as directory:
        asyncio.run(asyncio.wait_for(check(Path(sys.argv[1]), Path(directory)), timeout=60))
