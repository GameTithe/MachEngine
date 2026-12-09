# 마하엔진 03. 탑다운·3인칭 액션 프로토타입

기존 2단계 / 구현 실행계획 v1.0 분할본 / 2026년 12월 9일

범위: 물리·캐릭터·카메라·전투·적·애니메이션. 원문 PDF 28–30쪽. 본문은 원문 그대로 유지했다.

공통 설계·전문 용어·공식 출처는 [공통 문서](../00_Common/Maha_Common_Architecture_and_Contracts.md)를 함께 읽는다. 기존 작업 ID와 단계 간 선행 조건은 유지한다.

---

## 단계 2-A. 물리가 있는 전투 시험장

**진입 조건:** G1의 화면·장면·Luau 이동·CLI·패키지가 동작한다. 같은 first_action 프로젝트를 확장한다. 완전히 별개인 전투 데모를 만들어 기존 파이프라인을 우회하지 않는다.

| 작업·선행 | 구현 범위 | 산출물·통과 증거 |
| --- | --- | --- |
| S2-01 / S1-08 | 30m 시험장, 평지·벽·계단·경사. 멀티 요구 기록 | tests/fixtures, network_scope ADR. 수치·단위 일치 |
| S2-02 / 01 | Jolt adapter, motor, Character proxy, query·레이어 | engine/physics. 얇은 벽 대시·self 제외·경사/계단 |
| S2-03 / 01·S1-06 | fixed/post/end hook, 선언 상태, timer·event batch | scheduler·state store. 오류 callback 폐기·순서 검사 |
| S2-04 / 02·03 | 시점별 입력, 카메라 helper, sphere cast와 복귀 | camera profile·controller. 코너·천장·벽 시연 |

S2-02는 자유 평면 이동 backend를 CharacterVirtual로 교체한다. Character-layer query proxy를 발 위치·회전에 맞춰 갱신하고 WorldStatic·WorldDynamic 충돌과 가상 캐릭터 간 blocking을 각각 연결한다. 공격 감지용 proxy가 캐릭터를 두 번 밀거나 자기 자신을 맞게 해서는 안 된다.

S2-03에서 timer는 wall clock이 아닌 정수 tick으로 만료한다. 같은 scope의 구독·timer·coroutine은 behaviour 종료와 world 재시작에 함께 정리한다. 재현 검사는 동일 tick 입력을 30/60/144Hz 렌더 조건에서 재생해 허용 오차로 비교한다. 모든 기기에서 bit 동일이라는 의미는 아니다.

**멀티플레이 결정:** 로컬 fixture는 진행 가능하다. 최종 게임이 협동·대전이면 권한 서버·동기화·예측·저장 책임을 별도 ADR과 작업으로 추가한 뒤 전투·진행을 확장한다. 현재 문서에 네트워크 구현이 포함된 것으로 간주하지 않는다.

## 단계 2-B. Luau 전투·적·애니메이션

native는 이동·충돌·질의·pose를 제공하고 게임의 공격 조건과 피해는 scripts/player.luau, enemy.luau, game_rules.luau 및 Combat 모듈에 둔다. 하나의 GameRules가 피해를 반영하며 각 actor가 같은 피해를 다시 적용하지 않는다.

| 작업·선행 | 구현 범위 | 산출물·통과 증거 |
| --- | --- | --- |
| S2-05 / 02·03 | 이동·회피·공격·피격·사망과 Combat.resolveBatch | Luau·combat trace. 무적 경계·중복 hit·trade |
| S2-06 / 05 | 감지/이탈·추적·공격, grid A* 서비스 | enemy·navigation. 기둥 우회·도달 불가·상태 진동 방지 |
| S2-07 / S1-05·S2-03 | skin import, CPU pose, GPU skinning, clip 전환 | animation·skinned fixture. bind pose·90도 관절 비교 |
| S2-08 / 04·05·06·07 | HP·상태 HUD, 승패, 원본으로 재시작 | game_rules·HUD. 재시작20회 잔존 callback0 |

공격 인스턴스마다 serial을 증가시키고 맞힌 대상 집합을 초기화한다. 판정 tick에서 physics 질의를 수행해 후보를 event로 전달한다. GameRules는 생존·무적·진영·handle 유효성을 검사한 뒤 대상별 피해를 누적한다. 같은 tick trade와 사망1회를 검사한다.

GameRules는 모든 대상의 유효성을 먼저 계산한 후 권한이 선언된 상태를 한 buffer로 쓴다. 양쪽이 죽으면 defeat를 우선하며, 플레이어가 살아 있고 적 전원이 죽으면 victory다. actor의 무적·phase를 post/event에서 바꿔 결과를 순회 순서에 의존하게 만들지 않는다.

적은 10m에서 감지하고 12m 밖에서 추적을 해제하는 시험값을 사용한다. 서로 다른 진입·이탈 기준으로 경계 진동을 줄인다. 이동 실패와 경로 없음은 구분하며, 탐색 상한에 도달하면 반환된 truncated/partial 정보를 행동 규칙에서 처리한다.

스키닝과 clip은 보이는 동작을 담당하고 판정 시간은 tick이 결정한다. 초기 in-place clip은 character motor와 위치를 이중 적용하지 않는다. 모든 clip을 한 프레임에 강제 완성하거나 GPU가 필요 없는 검사만으로 애니메이션 화면을 합격 처리하지 않는다.

## 단계 2-C. G2 첫 프로토타입 완료

| 작업·선행 | 실행할 일 | 남길 증거 |
| --- | --- | --- |
| S2-09 / 08 | 입력 예약·tick step·상태 단언·GPU capture를 연결 | scenario runner, 결과 JSON, 입력 trace·PNG |
| S2-10 / 09 | 실제 API 수정 요청과 전체 전투 검사를 수행 | prototype package, reports/gates/G2.json |

G2 시연은 두 camera.mode 각각에서 이동→회피→공격→적 반응→승패→재시작을 끝까지 수행한다. 프로토타입의 임시 도형·간단한 재질은 허용하되 행동과 충돌이 화면·snapshot·trace에서 일치해야 한다.

**프롬프트 인수 요청 세 건:** “이동 속도를 5에서 6으로 바꿔”, “대시가 끝난 직후 공격할 수 있는 창을 추가해”, “적의 공격 준비 시간을 늘리고 공격 전에 표시해”. AI가 parameter 변경·Luau 규칙 변경·필요한 native/API 확장을 구분하고 각각 검사·재시작·결과를 보고한다. 초기 cancel 규칙을 바꾸는 두 번째 요청은 새 동작과 회귀 기준을 먼저 갱신한다.

G2의 수동 코드 편집0회는 사용자가 소스를 고치지 않았다는 뜻이다. 요구 설명·인증 설정·플레이 평가·시연 시작은 정상적인 사용 행위다. 실패를 정상본으로 복구한 건은 복구 성공으로 기록하고, 해당 기능 요청의 완료 수에는 넣지 않는다.

### 필수 검사 묶음

- 공격 6tick 동안 한 대상에는 피해1회, 서로 다른 두 대상에는 각각1회.
- 무적 [0,6) 경계와 대시 시작 기준42tick cooldown, 벽 관통 없음.
- 같은 tick 상호 공격과 양쪽 HP·dead가 순서와 무관하게 결정됨.
- 20회 재시작 뒤 위치·HP·입력·구독·timer가 초기화되고 이전 handle 거부.
- 코드 수정 후 오류면 정상 실행본 유지, 성공이면 새 revision으로 재시작.
- 개발 도구·모델 키가 없는 별도 환경에서 prototype package 실행.
