# 제작 AgentHost 진입점 명세

버전 1.0, 2026-12-09. S0-05에서 구현할 인터페이스이며 현재 실행 프로그램은 포함하지 않는다.

## 1. 사용자에게 보이는 CLI

```text
maha agent run --project project.json --prompt-file request.txt --json
maha agent status --run-id <uuid> --json
maha agent cancel --run-id <uuid> --json
```

Native C++ CLI의 `agent` namespace는 개발 도구 launcher다. 설정에 잠근 Node와 `tools/agent` 배포 엔트리를 인수 배열로 실행한다. 게임용 CommandService의 17개 semantic command와 독립된 제작 실행 인터페이스다. Shipping Player에는 포함하지 않는다. S0-03의 CLI가 생기기 전 bootstrap은 사용하는 외부 코딩 도구에서 진행한다.

`run`의 기본 동작은 완료 대기다. `--async`가 명시되면 journal에 접수한 뒤 `run_id`와 `accepted`만 반환한다. status는 이 ID로 조회한다. cancel은 취소 요청이며 프로세스·도구가 종료돼 최종 상태가 정리되기 전에는 `cancelled`라고 보고하지 않는다.

## 2. 입력과 상태

- project는 실제 프로젝트 manifest의 경로다. canonical path·project ID·읽은 revision을 기록한다.
- prompt-file은 UTF-8 요구 텍스트다. 텍스트를 shell command로 붙이지 않는다.
- API provider/model ID·credential 참조·예산·timeout·재시도 한도는 개발 사용자 설정에서 읽는다. credential 값을 prompt나 journal에 복사하지 않는다.
- 상태는 queued/running/succeeded/failed/cancelled/blocked를 사용한다. API 요청 성공과 기능 구현 성공은 다르다.
- blocked는 환경·인증·사용자 결정 등 필요한 입력이 없음을 뜻한다. 일반 C++/Luau 오류는 스스로 수정하는 작업 대상이다.

## 3. 최소 결과 envelope

`agent_protocol_version`, `run_id`, `status`, `project_id`, `source_revision_before`, `source_revision_after`, `engine_revision`, `summary`, `changes`, `checks`, `diagnostics`, `artifacts`, `usage`를 둔다. 없는 revision이나 usage는 null로 표현하고 측정값으로 만들지 않는다. 각 check는 실제 실행 여부, 명령의 구조화된 인수, exit code, 결과, artifact를 가진다. async 접수 응답에는 최종 checks/변경 성공을 채우지 않는다.

stdout은 단일 결과 JSON이며 스트리밍을 지원한다면 별도의 명시적 JSONL 모드를 둔다. 진행 로그는 stderr다. 엔진 명령의 request_id·job_id와 AgentHost의 run_id는 서로 연결해 기록하되 같은 개념으로 합치지 않는다.

## 4. 실제 작업 루프

1. 현재 capability·revision·관련 파일·실행 상태를 읽는다.
2. 데이터/Luau/HLSL/native 변경으로 분류하고 단일 요청의 완료 조건을 만든다.
3. 격리 후보에서 diff를 만들고 schema·type·compile·영향받는 fixture를 실행한다.
4. 명령 트랜잭션 또는 새 native build로 정상 후보를 반영한다. 0–2단계는 Player 재시작이다.
5. 같은 revision에서 상태·실제 화면·필수 회귀를 확인하고 결과를 보고한다.

엔진의 의미 명령으로 충분한 변경은 해당 명령을 사용한다. 엔진 기능·스크립트 자체의 수정은 소스 patch와 분석·빌드 경로를 사용한다. 미지원 기능을 이미 존재하는 것으로 꾸며 호출하지 않는다. 같은 실패가 반복되거나 설정 한도를 다 쓰면 이유와 재개 조건을 기록하고 중단한다.

## 5. 복구·완료 기준

통신 재시도는 원래 run_id와 엔진 request_id를 보존한다. commit 여부가 불명확하면 job/journal을 먼저 조회한다. 복구가 끝났어도 원래 요청이 구현되지 않았으면 failed 또는 blocked다. G0에서는 실제 API로 고의 오류를 수정하고 재빌드하며, G3에서는 10개 제작 요청의 코드 수정·검사를 사용자의 소스 편집 없이 수행한다.
