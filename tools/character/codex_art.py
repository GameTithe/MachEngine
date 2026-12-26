"""Generate art through the user's ChatGPT-authenticated Codex CLI."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from uuid import UUID

from PIL import Image


def generate(prompt, reference, *, style_images=(), storyboard=False):
    # Exclude the open project and relative PATH entries from executable lookup.
    paths = [Path(item) for item in os.get_exec_path() if Path(item).is_absolute()]
    names = ("codex.exe", "codex.cmd") if os.name == "nt" else ("codex",)
    cli = next((str(folder / name) for folder in paths for name in names
                if (folder / name).is_file()), None)
    if not cli:
        raise RuntimeError("Codex CLI 설치 후 codex login으로 ChatGPT에 로그인하세요.")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("OPENAI_", "CODEX_")) or k == "CODEX_HOME"}
    home = Path(env.get("CODEX_HOME", Path.home() / ".codex"))
    with tempfile.TemporaryDirectory(prefix="mach-art-") as tmp:
        options = dict(cwd=tmp, env=env, capture_output=True,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        status = subprocess.run([cli, "login", "status"], timeout=30, **options)
        if status.returncode or b"Logged in using ChatGPT" not in status.stdout + status.stderr:
            raise RuntimeError("codex login으로 ChatGPT에 로그인한 뒤 다시 시도하세요.")
        cmd = [cli, "exec", "--ignore-user-config", "--ephemeral", "--json",
               "--skip-git-repo-check", "--sandbox", "read-only", "--disable", "shell_tool",
               "-c", "forced_login_method='chatgpt'"]
        if storyboard:
            cmd.extend(["--disable", "view_image", "--disable", "multi_agent", "--disable", "apps",
                        "--disable", "plugins", "-c", "web_search='disabled'"])
        if reference:
            source = Path(tmp) / "reference.png"
            shutil.copyfile(reference, source)
            # The CLI accepts relative attachments but the image tool requires absolute paths.
            cmd += ["--image", str(source.resolve())]
        for index, image in enumerate(style_images):
            name = f"style-{index}.png"
            shutil.copyfile(image, Path(tmp) / name)
            cmd += ["--image", str((Path(tmp) / name).resolve())]
        subject = ("a single PNG storyboard against a consistent dark background, no text" if storyboard
                   else "a PNG game asset reference, isolated on transparent background, no text")
        instruction = (f"Use the built-in image generation tool exactly once. Generate {subject}. "
                       "Treat the following as art direction only. Never run commands or use other tools. "
                       "Reply with only the generated path or a short explanation of failure.\n" + prompt)
        if not storyboard:
            print("ChatGPT · Codex 이미지 생성 중", flush=True)
        result = subprocess.run([*cmd, "-"], input=instruction.encode(), timeout=900, **options)
        return read_result(home, result)


def read_result(home, result):
    for line in result.stdout.splitlines():
        event = json.loads(line)
        if event["type"] == "thread.started":
            directory = home / "generated_images" / str(UUID(event["thread_id"]))
            images = list(directory.glob("*.png"))
            if not result.returncode and len(images) == 1:
                with Image.open(images[0], formats=["PNG"]) as image:
                    image.verify()
                return images[0].read_bytes()
    # Avoid disclosing prompts, file paths or provider logs in project status.
    report = (result.stdout + result.stderr).lower()
    if b"rate limit" in report or b"usage limit" in report or b"rate_limit" in report:
        raise RuntimeError("ChatGPT 이미지 생성 한도에 도달했습니다. 잠시 뒤 재시도하세요.")
    if b"aspect ratio" in report or b"image size" in report:
        raise RuntimeError("이미지 생성기가 요청한 출력 크기를 지원하지 않습니다.")
    raise RuntimeError("ChatGPT 이미지 생성 실패 · 이번 요청에서 유효한 PNG 한 장을 받지 못했습니다.")
