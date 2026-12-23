"""Resolve the local tools used by an automatic character build."""
from contextlib import contextmanager
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

import requests


@contextmanager
def modeling_slot():
    """Serialize Pixal3D through Blender across projects, including manual CLI builds."""
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        create = kernel.CreateMutexW
        create.argtypes = (ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR)
        create.restype = wintypes.HANDLE
        wait = kernel.WaitForSingleObject
        wait.argtypes = (wintypes.HANDLE, wintypes.DWORD)
        wait.restype = wintypes.DWORD
        kernel.ReleaseMutex.argtypes = kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
        handle = create(None, False, r"Global\MachEngine.Character.Modeling.v1")
        if not handle:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            result = wait(handle, 0)
            if result == 258:  # WAIT_TIMEOUT
                print("다른 모델링 작업이 끝나기를 기다리는 중", flush=True)
                while result == 258:
                    result = wait(handle, 1000)
            if result not in (0, 128):  # Acquired or recovered after owner exited.
                raise ctypes.WinError(ctypes.get_last_error())
            try:
                yield
            finally:
                kernel.ReleaseMutex(handle)
        finally:
            kernel.CloseHandle(handle)
    else:
        import fcntl
        with (Path.home() / ".mach-character-modeling.lock").open("a+b") as handle:
            fcntl.flock(handle, fcntl.LOCK_EX)
            yield


def _blender():
    configured = os.getenv("BLENDER")
    if configured and Path(configured).is_absolute():
        if Path(configured).is_file():
            return configured
        raise FileNotFoundError("BLENDER 경로를 확인하세요.")
    if not configured and os.name == "nt":
        root = Path(os.getenv("ProgramFiles", "C:/Program Files")) / "Blender Foundation"
        candidates = [p for p in root.glob("Blender */blender.exe")
                      if p.is_file() and re.fullmatch(r"Blender \d+(\.\d+)*", p.parent.name)]
        if candidates:
            return str(max(candidates, key=lambda p: tuple(map(int, p.parent.name[8:].split(".")))))
    # Resolve only against explicit PATH entries, never the project's current folder.
    name = configured or "blender"
    if Path(name).name == name:
        for folder in os.get_exec_path():
            if Path(folder).is_absolute():
                executable = shutil.which(str(Path(folder) / name))
                if executable:
                    return executable
    raise FileNotFoundError("Blender 설치 또는 BLENDER 실행 파일 경로를 확인하세요.")


def _queue():
    with requests.Session() as session:
        session.trust_env = False
        try:
            response = session.get("http://127.0.0.1:8197/api/queue", timeout=3, allow_redirects=False)
        except requests.ConnectionError:
            return None
        if response.status_code == 200:
            data = response.json()
            if isinstance(data, dict) and all(isinstance(data.get(k), list)
                                               for k in ("queue_running", "queue_pending")):
                return data
        raise RuntimeError("8197 포트에서 ComfyUI 대기열을 확인할 수 없습니다.")


@contextmanager
def ensure_runtime():
    blender = _blender()
    if _queue() is not None:
        yield blender
        return

    base = Path.home() / "MachAI"
    python = base / ".venv/Scripts/python.exe"
    script = base / "ComfyUI/main.py"
    if not python.is_file() or not script.is_file():
        raise FileNotFoundError("ComfyUI를 8197 포트에서 실행하거나 MachAI 가상환경을 설치하세요.")

    log = base / "character-server.log"
    print("로컬 3D 서버 시작 중", flush=True)
    with log.open("ab") as stream:
        server = subprocess.Popen(
            [python, script, "--listen", "127.0.0.1", "--port", "8197",
             "--disable-auto-launch", "--lowvram", "--reserve-vram", "1.2"],
            cwd=base, stdout=stream, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    ready = False
    try:
        deadline = time.monotonic() + 180
        while _queue() is None:
            if server.poll() is not None:
                raise RuntimeError(f"ComfyUI 시작 실패 · {log}")
            if time.monotonic() >= deadline:
                raise TimeoutError(f"ComfyUI 시작 시간 초과 · {log}")
            time.sleep(1)
        ready = True
        yield blender
    finally:
        if server.poll() is None:
            # A timed-out client can still have GPU work in flight.
            try:
                state = _queue()
                idle = state is not None and not state["queue_running"] and not state["queue_pending"]
                if idle or (not ready and state is None):
                    server.terminate()
                    server.wait(timeout=10)
            except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired):
                print(f"ComfyUI 종료 상태 확인 필요 · {log}", flush=True)
