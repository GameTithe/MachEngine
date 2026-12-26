import asyncio
import base64
from contextlib import redirect_stdout
from io import BytesIO, StringIO
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, call, patch

from PIL import Image

import author
import effect
import pipeline
from registry import parse, Registry


class AuthorTests(unittest.TestCase):
    def test_reference_only_storyboard_keeps_effect_rules_and_reports_progress(self):
        progress = Mock()
        art = Mock()
        art.generate.return_value = b"board"
        with tempfile.TemporaryDirectory() as temp, patch.dict("sys.modules", {"tools.character.codex_art": art}):
            target = author.concept(Path(temp), "", b"scene", progress=progress)
            self.assertEqual(target.read_bytes(), b"board")
            self.assertEqual(progress.call_args_list, [call("ChatGPT 콘티 응답 대기"), call("콘티 저장 중")])
            text = art.generate.call_args.args[0]
            self.assertIn("pure black background", text)
            self.assertIn("same camera angle", text)
            self.assertIn("Exclude weapons, characters", text)

    def test_reference_cannot_add_props_to_mcp_and_progress_reaches_draft(self):
        progress = Mock()

        def fake_run(cmd, **kwargs):
            if "login" in cmd:
                return subprocess.CompletedProcess(cmd, 0, b"Logged in using ChatGPT", b"")
            folder = kwargs["cwd"]
            progress.assert_called_with("Codex 응답 대기", activity=folder / "activity.txt")
            text = kwargs["input"].decode()
            self.assertIn("Exclude weapons, characters", text)
            self.assertIn("even if they appear in the reference or description", text)
            self.assertIn("load_effect(path='input.json')", text)
            self.assertIn("Preserve the locked layers", text)
            self.assertIn("render_preview", text)
            self.assertIn("save_effect(path='candidate.json')", text)
            self.assertEqual(json.loads(text.splitlines()[-1]), {"locked_layers": ["arc"], "art_direction": "검격"})
            (folder / "candidate.json").write_bytes(b"{}")
            return subprocess.CompletedProcess(cmd, 0, b"", b"")

        with patch("author.codex_cli", return_value=["codex"]), patch("author.subprocess.run", fake_run), \
                patch("author.PYTHON"), patch("effect.BINARY"), patch("effect.profile"), patch("effect.draft") as draft:
            author.generate(Path.cwd(), "검격", b"scene", b"{}", parent="base", locked=["arc"],
                            progress=progress)
            progress.assert_called_with("시안 검증 중")
            draft.assert_called_once_with(Path.cwd(), b"{}", parent="base", locked=["arc"], notes="검격",
                                          reference=b"scene", progress=progress)

    def test_prompt_only_keeps_commands_out_of_user_input(self):
        direction = "붉은 불꽃 & target% $(touch x)"
        calls = []

        def fake_run(cmd, **options):
            calls.append(cmd)
            if "login" in cmd:
                return subprocess.CompletedProcess(cmd, 0, b"", b"Logged in using ChatGPT")
            self.assertIn(direction.encode(), options["input"])
            self.assertIn(b"Exclude weapons, characters", options["input"])
            self.assertEqual(options["cwd"].joinpath("reference.png").read_bytes(), b"test")
            self.assertNotIn("OPENAI_API_KEY", options["env"])
            self.assertNotIn(direction, " ".join(map(str, cmd)))
            self.assertIn("--ignore-user-config", cmd)
            self.assertIn("read-only", cmd)
            for feature in ("shell_tool", "view_image", "multi_agent", "apps", "plugins", "image_generation"):
                self.assertEqual(cmd[cmd.index(feature) - 1], "--disable")
            self.assertIn('mcp_servers.aetherfx.default_tools_approval_mode="approve"', cmd)
            self.assertIn("mcp_servers.aetherfx.enabled_tools=" + json.dumps(author.TOOLS), cmd)
            self.assertIn("forced_login_method='chatgpt'", cmd)
            self.assertIn("mcp_servers.aetherfx.command", " ".join(map(str, cmd)))
            return subprocess.CompletedProcess(cmd, 0, b"", b"")

        with patch("author.codex_cli", return_value=["codex"]), patch("author.subprocess.run", fake_run), \
                patch("pathlib.Path.is_file", autospec=True, side_effect=lambda p: p.name != "candidate.json"), \
                patch.dict("os.environ", {"OPENAI_API_KEY": "not sent"}):
            with self.assertRaisesRegex(RuntimeError, "저장"):
                author.generate(Path.cwd(), direction, b"test")
        self.assertEqual(len(calls), 2)

    def test_concept_cli_reserves_stdout_for_json_and_uses_storyboard_prompt(self):
        with tempfile.TemporaryDirectory() as temp:
            folder = Path(temp)
            (folder / "codex.exe").touch()
            (folder / "codex").touch()
            project = folder / "Project"
            project.mkdir()
            (project / "project.maha.json").write_text("{}")
            uid = "ce18b70d-828a-4b9c-bbb7-791c487ee132"
            image = folder / "generated_images" / uid / "board.png"
            image.parent.mkdir(parents=True)
            Image.new("RGB", (80, 20), "#112233").save(image)

            def fake_run(cmd, **options):
                if "login" in cmd:
                    return subprocess.CompletedProcess(cmd, 0, b"Logged in using ChatGPT", b"")
                self.assertIn(b"storyboard", options["input"])
                self.assertIn(b"Exclude weapons, characters", options["input"])
                self.assertIn(b"pure black background", options["input"])
                self.assertIn(b"same camera angle", options["input"])
                self.assertNotIn(b"transparent background", options["input"])
                self.assertIn("view_image", cmd)
                event = json.dumps({"type": "thread.started", "thread_id": uid})
                return subprocess.CompletedProcess(cmd, 0, event.encode(), b"")

            argv = ["--project", str(project), "concept", "--direction", "푸른 검격", "--send"]
            output = StringIO()
            with patch.dict("os.environ", PATH=temp, CODEX_HOME=temp), patch("subprocess.run", fake_run), \
                    patch("registry.Path.home", return_value=folder), redirect_stdout(output):
                print(json.dumps(pipeline.execute(pipeline.arguments().parse_args(argv))))
            board = Path(json.loads(output.getvalue())["storyboard"])
            self.assertEqual(board.read_bytes(), image.read_bytes())

    def test_image_preparation_drops_metadata(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "reference.gif"
            frames = [Image.new("RGB", (200, 100), c) for c in ("red", "blue")]
            frames[0].save(path, save_all=True, append_images=frames[1:], comment="private")
            with Image.open(BytesIO(author.prepare(path))) as grid:
                self.assertEqual(grid.size, (1440, 600))
                self.assertNotIn("comment", grid.info)
                self.assertEqual(grid.getpixel((240, 150)), (255, 0, 0))
                self.assertEqual(grid.getpixel((720, 150)), (0, 0, 255))

    def test_cli_demands_explicit_authorization(self):
        with patch("sys.stderr"):
            for operation in ("publish --id test --trigger hit --example spark", "remove --id test",
                              "author --direction fire", "concept --direction flame"):
                with self.assertRaises(SystemExit):
                    pipeline.arguments().parse_args(["--project", ".", *operation.split()])


@unittest.skipUnless(effect.BINARY.is_file(), "AetherFX 설치가 필요합니다.")
class IntegrationTests(unittest.TestCase):
    def test_video_frames(self):
        import av
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "타격 참고.mp4"
            with av.open(str(path), "w") as output:
                stream = output.add_stream("mpeg4", rate=6)
                codec = stream.cctx if hasattr(stream, "cctx") else stream
                codec.width, codec.height, codec.pix_fmt = 128, 64, "yuv420p"
                for i in range(6):
                    frame = av.VideoFrame.from_image(Image.new("RGB", (128, 64), (i * 20, 0, 0)))
                    for packet in stream.encode(frame):
                        output.mux(packet)
                for packet in stream.encode():
                    output.mux(packet)
            with Image.open(BytesIO(author.prepare(path))) as grid:
                for i in range(6):
                    r, _, _ = grid.getpixel((240 + i % 3 * 480, 150 + i // 3 * 300))
                    self.assertAlmostEqual(r, i * 20, delta=4)

    def test_publish_and_unbind(self):
        with tempfile.TemporaryDirectory() as temp, patch("registry.Path.home", return_value=Path(temp)):
            p = Path(temp) / "project"
            p.mkdir()
            (p / "project.maha.json").write_text("{}")

            def run(args):
                return pipeline.execute(pipeline.arguments().parse_args(["--project", str(p), *args.split()]))
            review = run("draft --example sword_strike --control hue 40")
            self.assertFalse((p / "assets").exists())
            entry, = run(f"publish --revision {review['revision']} --trigger startup --loop --id fx --approve")
            self.assertEqual(entry["sha256"], review["sha256"])
            self.assertEqual(parse(Registry(p).effect(entry))["name"], "Sword Strike")
            self.assertFalse(run("disable --id fx --approve")[0]["enabled"])
            self.assertTrue(run("enable --id fx --approve")[0]["enabled"])
            self.assertEqual(run("remove --id fx --approve"), [])

    def test_real_stdio_review_before_save(self):
        from mcp import ClientSession, StdioServerParameters, stdio_client

        async def smoke(folder, locked=False):
            config = author.config(folder)
            overrides = dict(flag.split("=", 1) for flag in config if flag != "-c")
            server = StdioServerParameters(command=json.loads(overrides["mcp_servers.aetherfx.command"]),
                                           args=json.loads(overrides["mcp_servers.aetherfx.args"]),
                                           cwd=folder)
            async with stdio_client(server) as streams, ClientSession(*streams) as session:
                await session.initialize()
                tools = {tool.name for tool in (await session.list_tools()).tools}
                self.assertEqual(tools, set(author.TOOLS))
                self.assertFalse({"export_effect", "analyze_reference", "compare_reference"} & tools)

                async def call(name, expect_error=False, **args):
                    result = await session.call_tool(name, args)
                    self.assertEqual(result.is_error, expect_error, result.content[0].text[:200])
                    self.assertEqual((folder / "activity.txt").read_text(encoding="ascii"), name)
                    return result
                await call("create_effect", True, template="unexpected.json")
                await call("load_effect", path="input.json")
                await call("save_effect", True)
                await call("set_control", id="hue", value=-110)
                preview = await call("render_preview", out_dir="../other", video=True)
                self.assertIsNone(preview.structured_content)
                received = next(x for x in preview.content if x.type == "image")
                self.assertEqual(base64.b64decode(received.data), (folder / "frames/contact_sheet.png").read_bytes())
                if locked:
                    await call("save_effect", True)
                    self.assertFalse((folder / "candidate.json").exists())
                    return
                await call("save_effect", path="wrong.json")
                self.assertFalse((folder / "wrong.json").exists())
                doc = parse((folder / "candidate.json").read_bytes())
                self.assertEqual(next(c["value"] for c in doc["controls"] if c["id"] == "hue"), -110)
                await call("set_control", id="hue", value=-90)
                await call("save_effect", True)
        with tempfile.TemporaryDirectory(prefix="MachFX 실기 ") as temp:
            folder = Path(temp)
            (folder / "input.json").write_bytes(effect.example("sword_strike"))
            asyncio.run(asyncio.wait_for(smoke(folder), timeout=60))
            (folder / "candidate.json").unlink()
            (folder / "locks.json").write_text('["impact"]', encoding="utf8")
            asyncio.run(asyncio.wait_for(smoke(folder, locked=True), timeout=60))


if __name__ == "__main__":
    unittest.main()
