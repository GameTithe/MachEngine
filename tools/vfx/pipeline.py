"""Offline draft, optional ChatGPT/MCP authoring, then explicit publication."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

import effect
from registry import Registry, TRIGGERS, parse, read


def source(reg, args):
    if args.example:
        return effect.example(args.example)
    if args.revision:
        return effect.revision(reg.work, args.revision)[1]
    if args.source:
        return read(args.source)
    return None


def add_source(parser, *, required=True):
    choice = parser.add_mutually_exclusive_group(required=required)
    choice.add_argument("--example", help="설치된 예제 ID")
    choice.add_argument("--source", type=Path, help="절차형 AetherFX JSON")
    choice.add_argument("--revision", help="기존 시안 ID")


def arguments():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--project", type=Path, required=True)
    actions = cli.add_subparsers(dest="action", required=True)
    actions.add_parser("list", help="현재 프로젝트 이펙트 목록")
    actions.add_parser("examples", help="로컬 예제 목록")
    draft = actions.add_parser("draft", help="오프라인에서 시안 렌더링 및 검수")
    add_source(draft)
    draft.add_argument("--seed", type=int)
    draft.add_argument("--speed", type=float)
    draft.add_argument("--control", type=str, nargs=2, action="append", metavar=("ID", "VALUE"), default=[])
    draft.add_argument("--hide", action="append", default=[])
    for operation in ("concept", "author"):
        ai = actions.add_parser(operation, help="ChatGPT 콘티 또는 AetherFX MCP 생성 · 구독 한도 적용")
        ai.add_argument("--direction", required=True)
        ai.add_argument("--reference", type=Path)
        ai.add_argument("--send", action="store_true", required=True,
                        help="방향, 선택한 이미지/영상 요약 프레임 및 이펙트 입력을 ChatGPT에 전송")
        if operation == "author":
            add_source(ai, required=False)
            ai.add_argument("--lock", default=[], action="append")
    publish = actions.add_parser("publish", help="효과 및 이벤트 등록 · 같은 ID는 교체")
    add_source(publish)
    publish.add_argument("--trigger", choices=list(TRIGGERS), required=True)
    publish.add_argument("--loop", action="store_true")
    publish.add_argument("--offset", type=float, nargs=3, default=[0, 0, 0], metavar=("X", "Y", "Z"))
    publish.add_argument("--scale", type=float, default=1.0)
    for op in ("enable", "disable", "remove", "publish"):
        parser = publish if op == "publish" else actions.add_parser(op)
        parser.add_argument("--id", required=True)
        parser.add_argument("--approve", action="store_true", required=True, help="프로젝트 갱신 승인")
    return cli


def execute(args):
    reg = Registry(args.project)
    action = args.action
    if action == "examples":
        return effect.examples()
    if action in ("concept", "author"):
        from author import concept, generate, prepare
        reference = prepare(args.reference) if args.reference else None
        if action == "concept":
            return {"storyboard": str(concept(reg.work, args.direction, reference))}
        return generate(reg.work, args.direction, reference, source(reg, args),
                        parent=args.revision, locked=args.lock)
    if action == "draft":
        data = source(reg, args)
        if args.seed is not None or args.speed is not None or args.control or args.hide:
            data = effect.edit(data, controls={k: float(v) for k, v in args.control},
                               layers={name: False for name in args.hide}, seed=args.seed, speed=args.speed)
        return effect.draft(reg.work, data, parent=args.revision)
    entries, expected = reg.snapshot()
    if action == "list":
        return entries
    if action == "publish":
        data = source(reg, args)
        if not args.revision:
            effect.draft(reg.work, data)
        else:
            effect.profile(parse(data))
        return reg.update(expected, args.id, data=data, trigger=args.trigger, loop=args.loop,
                          offset=args.offset, scale=args.scale)
    return reg.update(expected, args.id, enabled={"enable": True, "disable": False, "remove": None}[action])


if __name__ == "__main__":
    try:
        print(json.dumps(execute(arguments().parse_args()), ensure_ascii=True, allow_nan=False, indent=2))
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"MachFX · {error}", file=sys.stderr)
        sys.exit(1)
