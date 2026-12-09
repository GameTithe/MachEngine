# 마하엔진 구현 수용 검사 계획

문서 버전 1.0. 작성일 2026-12-09. **상태: planned.**

이 폴더는 앞으로 구현할 테스트의 입력·기대 결과·필요한 증거를 정의한다. 엔진이나 테스트 실행기는 포함하지 않으며, 이 문서를 생성했다는 사실은 어느 기능의 구현 완료나 통과를 뜻하지 않는다.

## 파일과 사용 순서

- `scenarios.json`: 0~7단계의 안정적인 ID를 가진 수용 검사 40개.
- `fixtures.json`: 공통 좌표·시간·전투 규칙과 각 시험 장면·환경의 선언.
- 이 문서: 실행·판정·증거 수집 방법과 시나리오 색인.

구현 담당자는 현재 작업에 해당하는 사례를 선택하고 실제 테스트 코드를 작성한다. JSON의 setup/actions/expected는 명세이며 지금 존재하는 CLI 명령이나 실행 함수가 아니다. fixture의 미래 경로도 엔진 프로젝트에 구현해야 할 대상이다. 구현한 runner에서 실제 기록을 얻은 뒤 pass/fail을 판단한다. source API·CLI 명세와 충돌하면 값을 임의로 바꾸지 말고 계약을 먼저 맞춘다.

## 공통 실행 계약

시뮬레이션은60Hz다. world는 LH, +X전방/+Y오른쪽/+Z위, 단위m이며 캐릭터 transform 위치는 발바닥 위치다. 모든 시간 구간은 `[start,end)`를 사용한다. 예를 들어 공격을tick0에 시작하면 준비 `[0,9)`, 판정 `[9,15)`, 회복 `[15,30)`이다. 대시는 `[0,12)`, 무적은 `[0,6)`, 쿨다운은 시작tick 기준42tick이다.

기본 player HP100·이동5m/s·대시20m/s, 기본 공격25이며 enemy HP100·이동2.5m/s·공격10이다. enemy 준비/판정/회복은30/6/54tick이다. 수치는 첫 시험용 fixture이며 최종 게임 밸런스나 분량을 제한하지 않는다. `thin_wall`, `stairs`, `slopes`, `camera_corridor`의 추가 물리·카메라 값은 해당 fixture 전용 override다.

이전 tick부터 있던 행동 counter는 on_fixed_update 시작에 한 번 진행한다. 해당 tick에 새 행동을 시작하면 age0·remaining duration으로 설정하고 다시 증가/감소하지 않는다. player 공격은 phase=attack의 phase_tick0..29(준비9/판정6/회복15), enemy는 phase=attack의0..35(준비30/판정6) 뒤 phase=recover의0..53(회복54)을 사용한다.

### 같은 tick의 피해와 사망

고정 tick의 순서는 `on_fixed_update → physics → on_post_physics → frozen event dispatch → on_end_tick → animation`이다. `on_post_physics`에서 hit 후보를 만들고, 단일 GameRules 구독이 `on_event`에서 후보만 수집한다. **GameRules.on_end_tick의 Luau `Combat.resolveBatch`가 게임 규칙을 처리**한다. C++는 공간 질의·generic phase hook·event queue를 제공하며 전투 전용 피해 루프를 구현하지 않는다.

고정한 batch 시작 상태의 생존·무적·중복 여부로 유효 hit를 판정한다. 대상별 피해 합계를 적용해 HP를0 이상으로 clamp하고 HP·Dead·결과 상태를 하나의 callback buffer에 기록한다. 성공한 callback은 해당 tick의 끝에 원자적으로 commit한다. 같은 batch에서 확정된 공격은 상대의 사망 처리 순서 때문에 취소하지 않아 상호 치명타를 허용한다. 이미 Dead 상태였던 객체의 새 hit는 거부한다.

player/enemy는 post/event/end callback에서 phase·무적·HP 등 hit eligibility를 변경하지 않는다. GameRules는 모든 hit 자격을 batch 시작 상태에서 먼저 계산한 뒤 쓰기를 기록하고, HP·Dead·결과를 end tick에서 단독 commit한다.

batch dispatch 중이나 이후 on_end_tick에서 emit한 새 사건은 다음 tick으로 넘긴다. 따라서 Dead 상태는 현재 tick에 반영되지만 entity.died 알림은 다음 tick에 객체당1회 전달된다. 사망 알림을 기다려서 HP 차감이나 승패를 처리하지 않는다. hit buffer는 매 batch 비우는 임시 Luau 메모리이며 저장 상태에 포함하지 않는다.

승패는 같은 on_end_tick의 최종 상태로 판정한다. player가 Dead이면 **defeat를 우선**하고, player가 생존하면서 모든 enemy가 Dead이면 victory, 나머지는 playing이다. 양쪽 치명타 trade는 defeat이며 hit 열거 순서를 바꿔도 이 결과가 유지되어야 한다.

중복 키는 `attack_instance_id`와 대상 handle의 world_epoch·index·generation 전체다. 서로 다른 대상에게 각각 한 번 피해를 주며 같은 index의 새 generation이나 새 world_epoch를 옛 대상으로 취급하지 않는다.

### 원본 revision과 세션 상태

프로젝트 원본 revision은 성공한 commit에서만 증가한다. 시뮬레이션 tick·체력·이동·캡처는 별도 session 상태다. 같은 request ID와 payload 재시도는 기존 job/결과를 반환해 중복 commit을 막는다. commit 후의 재시도는 옛 expected revision이라는 이유로 새 실패를 만들지 않는다. 같은 ID에 다른 payload는 충돌로 거부하고, 새 ID의 stale 원본 revision은 원자적으로 거부한다.

T-CMD-02는 0단계의 파일 후보·journal만으로 revision 충돌을 검사한다. Player 실행·tick·snapshot·GPU capture가 원본을 바꾸지 않는 검사는 1단계 T-WORLD-01에서 수행한다. T-WORLD-01은 World 검사와 실제 capture를 묶은 contract 검사이므로 GPU 부분을 headless 성공만으로 대체하지 않는다.

### 스크립트 적용 단계

0~2단계의 script 변경은 검사 후 scene/Player 재시작으로 검증한다. 3단계에서 지원하는 상태 보존 reload를 따로 구현한다. reload20회 검사에서는 tick120을 멈춘 채 매 교체 후 HP75·cooldown18·활성 subscription1·이전 callback/timer/coroutine 잔존0을 확인한다. pause 중에는 이벤트 dispatch를 기대하지 않는다. 마지막 교체 뒤 진단 이벤트1회를 enqueue하고1tick만 진행해 handler1회·HP75·cooldown17을 확인한 후 scene을 파괴해 등록0을 검사한다. 이때 공격·피해·새 행동 입력은 비활성화한다. 메모리 allocator cache가 즉시0바이트가 되는 것은 조건이 아니다.

## 검사 종류와 가능한 증거

| kind | 실행 목적 | 인정할 증거 |
|---|---|---|
| unit | 독립 규칙·변환 검사 | 실제 test runner 결과, 입력과 기대값 |
| contract | command·schema·파일·오류 경계 | request/response, revision, exit code, artifact |
| headless | 화면 없는 고정 tick 게임 검사 | 입력 tick, 상태/이벤트 trace, 검증 결과 |
| gpu | 렌더러·화면·GPU 수명 | 실제 GPU 실행, capture, validation/성능 로그 |
| manual | 조작감·전체 플레이·사용자 동작 | 고정 체크리스트, 관찰/영상, 담당자 판정 |
| steam | 실제 배포·설치·공개 상태 | 대상 AppID·build ID·설치 결과·플랫폼 상태 |

현재 목록에 unit 전용 사례가 없더라도 구현자는 충돌 없이 더 작은 unit 검사를 추가할 수 있다. 수용검사를 그대로 구현 코드를 복제하는 단위검사로 대체하지 않는다. GPU 사례는 headless 성공만으로 통과 처리하지 않는다. Steam 사례는 fake 응답이나 업로드 exit code만으로 실제 공개를 증명하지 않는다.

## 결과 기록 형식

실행 결과는 명세 파일을 덮어쓰지 않고 별도 `results/<run_id>/`에 남긴다. 최소 항목은 `case_id`, `status`(passed/failed/blocked), `engine_build`, `game_revision`, `project_revision`, `loaded_project_revision`, `session_id`, `tick`, `fixture_revision`, `model_id`(해당 시), `OS/CPU/GPU/driver`, `seed`, `started_at`, `duration`, `observed`, `evidence_paths`, `failure_reason`이다. 외부 AppID와 비밀번호·키를 혼동하지 않으며 인증정보는 결과에 넣지 않는다.

expected 항목 하나라도 검증하지 못하면 passed로 기록하지 않는다. 환경·자산·권한이 없으면 blocked로 남긴다. AI가 오류를 고쳐 성공했다면 실패 시도와 최종 성공을 모두 보존한다. 요청 실패 후 정상본으로 복구한 결과는 복구 성공이며 요청 구현 성공과 구분한다.

## 결정성과 성능의 범위

동일 build·도구·환경·seed·입력·tick을 보존해 재현을 돕는다. 다른 CPU·OS·물리 설정이나 스레딩 조건의 비트 동일성, 네트워크 rollback의 결정성을 이 프로토타입이 보장하지 않는다.

성능 측정은 지정 build·GPU·driver·scene·style·적 수·VSync·frame cap을 고정해20초 warmup 후180초를3회 기록한다. CPU/GPU/Luau/GC, frame-time p50/p95/p99,50ms초과 hitch, RAM/VRAM, 로딩을 남긴다. 이 절차 자체는60fps 달성이나 최소사양의 근거가 아니다. 최종 수용 threshold는 실제 게임·대상기기 결정 후 별도 버전으로 고정한다.

## 출시 사례 실행 원칙

5단계의 실제 release-scope manifest가 있어야 전체 게임 검사로 평가한다. 독립 패키지는 Node.js·compiler·Luau CLI·제작 API 키 없이 실행한다. 필요한 OS/driver/redistributable은 명시한다. `animation_reference`와 `save_corpus`는 현재 binary가 포함되지 않은 생성 명세이므로 구현 단계에서 실제 asset/파일과 기준값을 준비해야 한다.

Steam beta는 이름만으로 비공개가 아니므로 접근 설정을 확인한다. `SetLive` beta 업로드, default 전환, review 승인, 실제 공개를 별도 상태로 기록한다. 상점 검토를 먼저 제출하고 build 검토 전에 검사한 RC를 default에 배치한다. 첫 출시 전 앱의 default 설정 자체는 최초 공개가 아니지만 이미 출시된 앱의 default 변경은 고객 업데이트에 영향을 준다. 공개 검사는 해당 버전·시점의 출시 의사가 있을 때만 수행한다. 대기조건과 설문은 실제 앱의 현재 상태를 확인하며 문서의 오래된 숫자를 고정 로직으로 넣지 않는다.

## 전체 시나리오 색인

총40개: 0단계 7개, 1단계 7개, 2단계 12개, 3단계 4개, 4단계 2개, 5단계 4개, 6단계 3개, 7단계 1개.

| ID | 단계 | 종류 | 내용 |
|---|---:|---|---|
| T-ENV-01 | 0 | contract | 환경 진단과 누락 도구 안내 |
| T-BUILD-01 | 0 | contract | 고정 도구로 새 작업 폴더 빌드 |
| T-SCRIPT-01 | 0 | contract | Luau strict 오류와 AI 수정 |
| T-CMD-01 | 0 | contract | 동일 request_id의 중복 실행 방지 |
| T-CMD-02 | 0 | contract | stale project revision의 원자 거부 |
| T-RECOVERY-01 | 0 | contract | 작업 중단 후 재개 |
| T-AGENT-01 | 0 | contract | 실제 모델 연결과 API 실패 진단 |
| T-WORLD-01 | 1 | contract | 좌표·handle 수명·원본과 실행 상태 분리 |
| T-MOVE-01 | 1 | headless | 고정 tick 이동 거리 |
| T-RENDER-01 | 1 | gpu | 창·깊이·resize·minimize |
| T-RENDER-02 | 1 | gpu | GPU 자원 수명과 frame context |
| T-SCRIPT-02 | 1 | contract | Luau 변경을 검사 후 재시작 적용 |
| T-ASSET-01 | 1 | contract | 누락 자산의 명시적 실패 |
| T-PACK-01 | 1 | gpu | 초기 Windows 패키지 실행 |
| T-COLLISION-01 | 2 | headless | 고속 대시의 얇은 벽 관통 방지 |
| T-COLLISION-02 | 2 | headless | 계단과 경사 허용 경계 |
| T-COMBAT-01 | 2 | headless | 공격의 반개구간과 tick 경계 |
| T-COMBAT-02 | 2 | headless | 다중 hurtbox·다중 대상의 중복 피해 방지 |
| T-COMBAT-04 | 2 | headless | 대시 무적 구간과 쿨다운 |
| T-COMBAT-05 | 2 | headless | 동일 tick 상호 치명타 trade |
| T-COMBAT-06 | 2 | headless | 죽은 객체·stale handle의 후속 피해 거부 |
| T-ENEMY-01 | 2 | headless | 적의 추적·공격·회복 상태 |
| T-RESTART-01 | 2 | headless | 승패와 재시작20회 |
| T-CAMERA-01 | 2 | gpu | 탑다운 조준과 3인칭 가림 |
| T-INPUT-01 | 2 | manual | focus와 UI 입력 소유권 |
| T-ANIM-01 | 2 | gpu | 스키닝 기준 pose와 전투 구간 |
| T-EDIT-01 | 3 | contract | 에디터·CLI 공통 상태와 undo |
| T-RELOAD-01 | 3 | headless | 상태 보존 reload20회와 callback 정리 |
| T-RELOAD-02 | 3 | contract | 오류 후보와 비호환 상태 구조 |
| T-AI-01 | 3 | manual | 연속 자연어 수정10건 |
| T-STYLE-01 | 4 | gpu | 같은 게임의 PBR·툰 비교 |
| T-PERF-01 | 4 | gpu | 고정 조건의 성능 기준선 |
| T-SAVE-01 | 5 | contract | 지원 저장 migration과 미래 버전 거부 |
| T-SAVE-02 | 5 | contract | 저장 중단과 손상 파일 복구 |
| T-RELEASE-01 | 5 | gpu | 독립 Release 패키지와 누출 검사 |
| T-GAME-01 | 5 | manual | 확정한 게임 전체 흐름 수용 검사 |
| T-STEAM-01 | 6 | steam | Steam preview·비공개 beta 설치 |
| T-STEAM-02 | 6 | steam | default 전환과 공개 상태 분리 |
| T-STEAM-03 | 6 | steam | 실제 출시 조건과 공개 후 설치 |
| T-UPGRADE-01 | 7 | contract | 이전 프로젝트·저장 호환과 복구 |
