"""Optional MotionLab bridge. No video packages or downloads in the engine's Python."""

import hashlib
import importlib.util
import io
import json
import math
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MAX_BYTES = 32 * 1024**2
MAX_FRAMES = 901
MAX_SECONDS = 15
_MODEL = "models/pose_landmarker_heavy.task"
_MODEL_SHA256 = "64437af838a65d18e5ba7a0d39b465540069bc8aae8308de3e318aad31fcbc7b"
_STAGES = {"extract": ".mpenv/Scripts/python.exe", "prepare": ".venv/Scripts/python.exe"}


def _local(path):
    return isinstance(path, Path) and path.is_absolute() and not path.drive.startswith("\\")


def _installation():
    root = Path(os.environ.get("MAHA_MOTION_LAB") or Path.home() / "Desktop" / "MachMotionLab")
    if not _local(root):
        raise ValueError("MAHA_MOTION_LAB에는 로컬 설치 폴더의 절대 경로가 필요합니다.")
    root = root.resolve()
    for name in (*_STAGES.values(), _MODEL, "mp_pose.py", "motion.py"):
        item = root / name
        if not item.is_file() or item.resolve() != item:
            raise ValueError(
                "영상 변환에는 MachMotionLab의 CPU 환경과 포즈 모델이 필요합니다. 설치를 확인하세요."
            )
    return root


def _run(root, work, stage, timeout):
    env = dict(os.environ, CUDA_VISIBLE_DEVICES="-1", OMP_NUM_THREADS="2", OPENBLAS_NUM_THREADS="2")
    try:
        attempt = subprocess.run(
            [root / _STAGES[stage], "-I", "-B", "-X", "utf8", Path(__file__).resolve(), stage, root],
            cwd=work,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=timeout,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
    except subprocess.TimeoutExpired as error:
        raise ValueError("영상 변환 시간 초과. 더 짧은 영상을 선택하세요.") from error
    if attempt.returncode:
        failure = work / "error.txt"
        if failure.is_file():
            raise ValueError(failure.read_text(encoding="utf-8")[:240])
        raise ValueError("로컬 영상 변환에 실패했습니다. MachMotionLab 설치와 영상 형식을 확인하세요.")


def convert(source: Path, destination: Path, progress=print) -> dict:
    """Use a private snapshot. Leave no published file on failure or cancellation."""
    from .motion import read_take

    if (
        not _local(source)
        or source.suffix.lower() != ".mp4"
        or source.resolve() != source
        or not source.is_file()
    ):
        raise ValueError("등록된 로컬 MP4 영상을 선택하세요.")
    if not _local(destination) or not destination.name.lower().endswith(".pose.json"):
        raise ValueError("동작 파일은 .pose.json 확장자가 필요합니다.")
    if destination.exists() or destination.resolve() != destination or not destination.parent.is_dir():
        raise ValueError("새 작업 폴더의 동작 파일을 지정하세요.")
    if not 16 <= source.stat().st_size <= MAX_BYTES:
        raise ValueError("MP4 영상 크기는 32 MiB 이하여야 합니다.")
    with source.open("rb") as stream:
        data = stream.read(MAX_BYTES + 1)
    if len(data) > MAX_BYTES or data[4:8] != b"ftyp":
        raise ValueError("MP4 파일의 형식과 크기를 확인하세요.")
    root = _installation()
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        work = Path(tmp)
        (work / "input.mp4").write_bytes(data)
        progress("로컬 CPU로 영상 속 전신 자세 추출 중")
        _run(root, work, "extract", 180)
        progress("발 접촉 구간과 동작 길이 확인 중")
        _run(root, work, "prepare", 30)
        take = read_take(work / "processed.json")
        report = json.loads((work / "report.json").read_bytes())
        checked = work / "checked.pose.json"
        checked.write_text(json.dumps(take, allow_nan=False, separators=(",", ":")), encoding="utf-8")
        os.link(checked, destination)
    return report


def _module(path):
    # Load only the installed MotionLab source. Never add a project directory to sys.path.
    spec = importlib.util.spec_from_file_location("motionlab_" + path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _check_stream(fps, frames, duration, width, height):
    if not (1 <= fps <= 120 and 0 <= frames <= MAX_FRAMES):
        raise ValueError("1~120fps, 최대 901프레임의 영상이 필요합니다.")
    if duration is not None and not 0.15 <= duration <= MAX_SECONDS + 0.0001:
        raise ValueError("영상에서 0.15~15초 구간을 잘라서 사용하세요.")
    if min(width, height) < 32 or max(width, height) > 4096 or width * height > 4096 * 2160:
        raise ValueError("최대 4096×2160 또는 2160×4096 해상도의 영상이 필요합니다.")


def _extract(root):
    import av
    import mediapipe as mp
    import numpy as np

    decoder = _module(root / "mp_pose.py")
    model = (root / _MODEL).read_bytes()
    if hashlib.sha256(model).hexdigest() != _MODEL_SHA256:
        raise ValueError("MachMotionLab의 포즈 모델 체크섬을 확인하세요.")
    vision = mp.tasks.vision
    config = vision.PoseLandmarkerOptions(
        base_options=mp.tasks.BaseOptions(
            model_asset_buffer=model, delegate=mp.tasks.BaseOptions.Delegate.CPU
        ),
        running_mode=vision.RunningMode.VIDEO,
        num_poses=1,
        output_segmentation_masks=False,
    )
    # Fixed demuxer and memory-backed input. No playlists or external MP4 data references.
    options = {
        "protocol_whitelist": "",
        "enable_drefs": "0",
        "use_absolute_path": "0",
        "max_pixels": "8847360",
    }
    source = io.BytesIO(Path("input.mp4").read_bytes())
    started = time.monotonic()
    with av.open(source, mode="r", format="mov", options=options) as video:
        if len(video.streams.video) != 1:
            raise ValueError("영상 트랙이 하나인 MP4가 필요합니다.")
        track = video.streams.video[0]
        codec = track.cctx
        if codec.name not in {"h264", "hevc", "mpeg4", "av1", "vp9"}:
            raise ValueError("지원하는 비디오 코덱으로 저장하세요. H.264를 권장합니다.")
        codec.thread_count = 2
        rate = float(track.average_rate or track.guessed_rate or 0)
        duration = float(track.duration * track.time_base) if track.duration else None
        size = codec.width, codec.height
        _check_stream(rate, track.frames, duration, *size)
        data = dict(
            names=decoder.NAMES, backend="mediapipe", fps=rate, detected=[], joints=[], uv=[], timestamps=[]
        )
        start = None
        previous = -1
        with vision.PoseLandmarker.create_from_options(config) as pose:
            for i, frame in enumerate(video.decode(track)):
                if (frame.width, frame.height) != size:
                    raise ValueError("중간에 해상도가 바뀌는 영상은 사용할 수 없습니다.")
                if time.monotonic() - started > 165:
                    raise ValueError("영상이 너무 오래 걸립니다. 구간을 줄여 주세요.")
                if frame.time is not None and start is None:
                    start = frame.time - i / rate
                t = i / rate if frame.time is None else frame.time - start
                if not math.isfinite(t) or t < 0 or (i and t <= data["timestamps"][-1]):
                    raise ValueError("영상의 프레임 시간 정보가 올바르지 않습니다.")
                if i >= MAX_FRAMES or t >= MAX_SECONDS:
                    raise ValueError("최대 15초, 901프레임의 영상을 선택하세요.")
                scale = min(1.0, 1280 / max(size))
                rgb = frame.reformat(round(size[0] * scale), round(size[1] * scale), format="rgb24")
                image = np.ascontiguousarray(np.rot90(rgb.to_ndarray(), round(frame.rotation / 90)))
                stamp = max(previous + 1, round(t * 1000))
                result = pose.detect_for_video(
                    mp.Image(image_format=mp.ImageFormat.SRGB, data=image), stamp
                )
                xyz, uv, _, found = decoder.decode_pose(result, image.shape[1], image.shape[0])
                data["timestamps"].append(t)
                data["detected"].append(found)
                data["joints"].append(xyz.round(7).tolist())
                data["uv"].append(uv.round(4).tolist())
                previous = stamp
    if len(data["timestamps"]) < 3:
        raise ValueError("유효한 영상 프레임이 너무 적습니다.")
    _check_stream(rate, len(data["timestamps"]), data["timestamps"][-1] + 1 / rate, *size)
    Path("raw.json").write_text(json.dumps(data, allow_nan=False), encoding="utf-8")


def _prepare(root):
    lab = _module(root / "motion.py")
    try:
        track = lab.prepare(lab.read("raw.json"), fps=30)
    except ValueError as error:
        raise ValueError(
            "전신을 충분히 추적하지 못했습니다. 한 명의 손발이 모두 보이는 구간을 선택하세요."
        ) from error
    lab.save("processed.json", track)
    report = {
        k: track[k]
        for k in ("backend", "fps", "source_frames", "detected_frames", "source_fps", "warnings")
    }
    report["frames"] = len(track["joints"])
    lab.save("report.json", report)


if __name__ == "__main__":
    try:
        {"extract": _extract, "prepare": _prepare}[sys.argv[1]](Path(sys.argv[2]))
    except ValueError as error:
        Path("error.txt").write_text(str(error)[:240], encoding="utf-8")
        raise SystemExit(1)
