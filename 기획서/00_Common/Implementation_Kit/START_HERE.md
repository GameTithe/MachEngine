# 마하엔진 구현 시작 안내

**이 명세팩의 첫 작업은 BACKLOG.json의 S0-01입니다.** 전체 0–7단계를 계획했으며 G0–G2가 첫 플레이 가능한 전투 프로토타입입니다. 이 팩은 구현 설계와 검사 입력을 제공합니다. 엔진 실행 파일과 C++/Luau 게임 소스는 앞으로 구현합니다.

## 1. 읽을 순서

1. `IMPLEMENTATION_PLAN.md`: 확정 요구, 구현 기본값, 모듈과 각 단계의 진입·작업·완료 기준.
2. `BACKLOG.json` 또는 `BACKLOG.csv`: 55개 작업의 선행 조건·산출물·수용 기준.
3. `CONTRACTS.md`: 장면·명령·Luau API·tick·상태와 오류 계약.
4. `RENDER_AND_ASSET_CONTRACTS.md`: 좌표·행렬·DX12 수명·physics·glTF·skinning·색 처리.
5. `AGENT_INTERFACE.md`: 사용자가 프롬프트를 입력하는 제작 CLI와 API 실행기.
6. `schemas`, `examples`, `api/game_api.json`, `tests/TEST_PLAN.md`: 실제 필드·타입과 구현 후 실행할 검사.

PDF와 이 팩의 Markdown 본문은 같은 버전입니다. 실행 계약을 바꾸면 본문·metadata·schema·예제·테스트를 함께 갱신하세요.

## 2. 확정 요구와 초기 기본값

사용자 확정: 마하엔진, 개인용 우선, 사용자 소스 수정 없이 제작, 엔진·게임 병행, 자체 C++ 엔진·렌더러, Luau 게임 로직, frontier LLM API, 3D 탑다운/3인칭 액션, Windows PC·Steam 우선. 보조 라이브러리는 사용할 수 있습니다.

착수 기본값: Windows x64·C++23·DX12/HLSL, CMake Presets, C++ CLI/CommandService, TypeScript strict 제작 AgentHost와 Node LTS, Jolt 어댑터, 60Hz, LH X전방/Y오른쪽/Z위, 행벡터·row-major, m/s/rad. 실제 compiler/SDK/DXC/보조 부품 버전은 S0-01에서 확인하고 잠급니다.

0–2단계는 수정 후보 검사 후 재시작하며 상태 보존 Luau reload는 S3-05입니다. PBR/툰 비교 후 주력 방향은 G4에서 선택합니다. 최종 멀티플레이, 게임 분량, 화풍, 최소 사양, 가격은 확정된 것으로 간주하지 마세요.

## 3. 처음 진행할 작업

| 순서 | 작업 | 먼저 확인할 결과 |
| --- | --- | --- |
| 1 | S0-01 | 실제 Windows 도구 탐지, 잠금 파일, 새 build 폴더에서 configure/build |
| 2 | S0-02 | ID·진단·수학·좌표 계약과 의미 있는 검증 |
| 3 | S0-03 / S0-04 | CLI 요청/응답과 Luau VM/Analysis 연결을 병행 |
| 4 | S0-05 / S0-06 | 실제 API 수정 루프와 후보 commit·중단 복구 |
| 5 | S0-07 | 고의 오류 수정·API 중단·재개·검사 증거로 G0 통과 |

구현 전의 `maha`를 호출해야만 bootstrap되는 순환 구조를 만들지 마세요. 처음에는 사용 중인 코딩 도구로 C++ 저장소와 CLI·AgentHost를 만든 뒤 자체 실행기로 인계합니다. 그 이후의 사용자 프롬프트 진입점은 `AGENT_INTERFACE.md`의 `maha agent run` 계약을 구현합니다.

## 4. 새 구현 세션에 붙여 넣을 지시문

> 이 폴더의 마하엔진 구현 명세를 읽고 S0-01부터 실제 구현해. 먼저 기존 파일과 Windows 도구 환경을 확인하고 실제 버전과 소스 상태를 기록해. 엔진/렌더러는 C++, 게임 로직은 Luau다. 사용자는 요구와 플레이 평가만 하고 코드는 네가 수정한다. BACKLOG의 선행 조건과 수용 기준을 따르고, 관련 schema/API/예제/검사를 함께 유지해. 문서의 명령이 이미 있다고 가정하지 마. 같은 요청을 중복 commit하지 않게 하고 정상본을 보존해. 수행한 검사·수행 못 한 검사·실제 artifact를 구분해 보고해. S0-01을 충분히 검증한 뒤 가능한 다음 작업으로 진행해.

## 5. 파일 수와 현재 상태

- 구현 작업 55개: 모두 `planned`.
- JSON Schema 12개와 JSON 예시 11개.
- Luau API 29개, lifecycle hook 6개.
- 엔진 semantic command 17개, 별도의 AgentHost launcher 계약.
- 수용 검사 40개와 fixture 정의 18개: 모두 실행 전 명세.
- `SPEC_VALIDATION_REPORT.json`: 동봉 데이터의 정합성 검사 결과.

`examples/project.json`은 향후 작성할 `scripts/player.luau`, `enemy.luau`, `game_rules.luau`를 참조합니다. `builtin://`도 구현할 URI 계약입니다. GLB·음원·저장 corpus는 fixture 설명에 따라 만들어야 합니다. 따라서 JSON 검증 성공이 현재 게임 실행 성공은 아닙니다.

## 6. 명세 데이터 재검사

Python 3.10 이상에서, 별도 환경에 `requirements.txt`를 설치한 뒤 실행할 수 있습니다. 이 Python 도구는 명세팩 확인용이며 출시 게임의 의존성이 아닙니다.

```text
python -m pip install -r requirements.txt
python validate_spec.py
```

다른 폴더에서 실행해도 기본 root는 검사 스크립트가 있는 폴더입니다. `--root`와 `--report`로 경로를 지정할 수도 있습니다. schema registry는 동봉 파일을 사용하며 `maha-engine.invalid`로 네트워크 접근하지 않습니다.

검사는 schema·예시·음성 사례·참조·backlog DAG·CSV 일치·API·숫자 fixture·hash를 확인합니다. **C++ 빌드·게임·GPU·실제 LLM API·Steam 검사는 수행하지 않습니다.** 기존 보고서의 `passed`는 해당 명세 검사에만 적용됩니다.

## 7. 작업 완료 기록

작업을 완료하면 해당 source/engine/project revision과 실제 check·artifact를 backlog의 `completion_evidence`에 연결하세요. failed/blocked/skipped를 passed로 바꾸지 마세요. 입력을 변경했다면 검사 보고서를 새로 만들고 이전 보고서를 새 입력의 결과로 사용하지 마세요.

로컬 시험의 성공만으로 최종 게임이 싱글플레이라고 확정하거나, 목표 1080p60을 측정 결과로 발표하지 마세요. 사용자의 최종 게임 결정과 실제 PC 성능은 해당 단계에서 기록합니다.
