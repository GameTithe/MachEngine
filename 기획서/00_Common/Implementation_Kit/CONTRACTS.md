# 마하엔진 프로토타입 구현 계약

문서 버전 1.0. 기준일 2026-12-09. 이 폴더의 JSON은 **아직 구현되지 않은 엔진의 목표 인터페이스와 검증용 예시**다. JSON 검증 통과를 C++ 빌드·게임 실행·렌더링 성공으로 해석하지 않는다. `maha`는 CLI 작업명이다.

## 1. 파일과 기준 버전

- `schemas/project.schema.json`: 프로젝트와 자산 ID, 입력, 스크립트 모듈 등록.
- `schemas/scene.schema.json`: UUID-keyed 객체와 닫힌 컴포넌트 집합.
- `schemas/scriptstate.schema.json`: 초기 player/enemy/game_rules 상태 저장 envelope.
- `schemas/player-params.schema.json`, `enemy-params.schema.json`: 게임 수치 명세.
- `schemas/player-state.schema.json`, `enemy-state.schema.json`: 각 모듈의 저장·재로드 상태 값.
- `schemas/game-rules-params.schema.json`, `game-rules-state.schema.json`: 중앙 GameRules의 대상 ID와 결과 상태. 당일 hit buffer는 저장하지 않는다.
- `schemas/command.schema.json`, `reply.schema.json`: 명령·응답 계약.
- `schemas/manifest.schema.json`: 패키지와 계약 예시 manifest 구분.
- `api/game_api.json`: Luau native API, lifecycle, 이벤트 payload, 타입 검사 연결.
- `examples/*.json`: 실제로 JSON Schema 검증한 데이터 예시. `reply.json`은 가상 성공 응답 형식이며 실행 결과가 아니다.

모든 schema dialect는 JSON Schema Draft 2020-12, 데이터 schema_version은 1, command protocol_version과 engine_api_version은 문자열 `0.1`이다. API 버전과 엔진 구현의 제품 버전은 별개다. `$id`의 `maha-engine.invalid`는 schema 식별용 예약 주소이며 네트워크에서 다운로드하지 않는다. 오프라인 schema registry에 동봉 파일을 등록한다.

## 2. 좌표, ID와 컴포넌트

세계는 LH, X 전방·Y 오른쪽·Z 위, 단위는 m·s·rad다. 수학은 row-vector·row-major를 기본으로 한다. Transform은 position, rotation_xyzw, scale이며 rotation은 x/y/z/w 순서의 단위 quaternion이다. 양수 scale만 허용한다. CharacterMotor 객체의 position은 발바닥 위치이며 기본 capsule은 radius 0.35m, total_height 1.8m, local_offset [0,0,0.9]다. motor가 별도의 충돌 형상을 중복 소유하지 않는다.

영속 ID는 소문자 UUID 문자열이다. project/scenes/assets/entities는 이 ID로 서로 참조한다. entities는 UUID를 key로 사용하고 이름을 참조키로 쓰지 않는다. 0단계 project create의 빈 장면을 위해 entities={}도 유효하다. runtime handle은 world epoch·index·generation을 가진 내부 값이고 Luau에는 opaque userdata로 제공한다. JSON에는 handle 숫자를 내보내지 않는다.

v0.1에는 runtime spawn/despawn을 넣지 않는다. 같은 PlayWorld 안에서 scene UUID를 새 객체에 재사용하지 않으며, 재시작은 새 epoch와 attack/subscription scope를 만든다. 공개 이벤트 payload와 hit_entity_ids는 UUID를 사용하되, emit 시 entity-reference 필드를 resolve해 native의 일반 event envelope에 epoch/index/generation stamp를 보관한다. dispatch와 callback commit에서 stamp를 다시 확인하고 stale 사건을 거부한다. 따라서 공개 JSON에 handle 정수를 추가하지 않고도 객체 수명 검사를 유지한다.

컴포넌트 종류는 Transform, MeshRenderer, Camera, CharacterMotor, Collider, Animator, ScriptBehaviour로 닫혀 있다. 첫 버전에서 새로운 종류를 추가하려면 명세와 검사기를 함께 갱신한다. Animator는 다음 자산 작업에서 채우며 현재 기본 예시는 동작 확인용 도형이다.

`builtin://debug/collider-visual`은 구현할 진단용 자산 계약이다. Collider의 **크기만** 읽어 로컬 원점 중심의 진단 메시를 만든다. Collider.local_offset은 메시 내부에 다시 넣지 않고 MeshRenderer.local_visual_offset으로 한 번 적용한다. floor·wall의 collider는 local_offset 0이고 실제 shape dimensions로 그린다. 캐릭터는 visual offset 0.9m다. 이 URI가 이미 실행기에서 지원된다는 뜻은 아니다.

## 3. schema 이후 필요한 의미 검사

JSON Schema만으로 다음 조건을 모두 표현하지 않는다. `project validate`와 `scene.apply`는 **schema 검사와 의미 검사를 함께** 수행해야 한다.

1. 프로젝트·장면 ID 및 revision 일치, 모든 참조 대상 존재, UUID key의 유일성, parent cycle 없음.
2. quaternion norm이 1에 가깝고 모든 숫자가 finite인지 검사. 초기 허용 오차 1e-4. 잘못된 값을 조용히 보정하지 않는다.
3. camera near < far, capsule total_height >= 2*radius, CharacterMotor에는 capsule Collider가 존재.
4. 0–2단계의 물리 Collider transform scale은 [1,1,1]. 형상 크기는 Collider에 기록한다. 비단위 물리 scale 지원은 별도 구현 과제로 남긴다.
5. ScriptBehaviour.module_key, module_asset_id, params_schema, state_schema가 project의 모듈 등록과 일치. params를 해당 params schema로 추가 검증한다.
6. health <= max_health, invulnerable ticks <= dash duration, clip key가 Animator에 존재, 선택한 schema와 상태 module key 일치.
7. 부동소수점 NaN/Infinity, 스키마에 없는 component property, 허용하지 않은 경로·파일 형식 거부.
8. 경로를 프로젝트 루트에서 정규화한 후 root 탈출·절대 경로·symlink/junction을 통한 외부 접근 여부 검사. 문자열 정규식은 OS 경로 검사를 대체하지 않는다.
9. enemy는 aggro_range < disengage_range이고 초기 값은 10m < 12m다. 입력 action의 kind와 값 형식·units가 일치해야 한다.
10. Hurtbox Collider는 CharacterMotor 아래의 자식 Entity에 둔다. 가장 가까운 CharacterMotor 조상을 피해 소유자(damage owner)로 삼으며 그런 조상이 없으면 거부한다. motor 이동 완료 후 자식 world transform과 Hurtbox를 동기화한다.

Character Collider의 원본 is_trigger=false는 motor가 충돌을 막는다는 뜻이다. 별도 Character query proxy는 Jolt IsSensor=true로 강제하며 원본 false를 복사하지 않는다. inner body는 생성하지 않는다. Character proxy와 자식 Hurtbox를 query해도 QueryHit.entity와 OverlapResult.entities는 동일한 damage owner Entity를 반환한다. OverlapResult는 owner를 중복 제거하고 UUID 순으로 정렬한 뒤 maxResults를 적용한다. 내부 shape ID는 진단용이며 공개 피해 대상 ID가 아니다. 일반 WorldStatic/WorldDynamic/Trigger Collider는 자신의 Entity를 반환한다.

현재 scriptstate schema의 모듈은 player/enemy/game_rules로 제한한다. 새 모듈은 3단계 metadata 생성 경로에서 자신만의 state schema와 type 정보를 등록한다. params는 게임 설정이고 state는 실행 상태다. 같은 객체에 섞어 저장하지 않는다.

## 4. 지원 명령과 CLI 대응

| CLI | command envelope 이름 | 구현 단계/대상 |
| --- | --- | --- |
| `maha doctor` | `doctor` | 0, 도구·환경 검사 |
| `maha capabilities` | `capabilities` | 0, 지원 기능·schema 조회 |
| `maha project create` | `project.create` | 0, 원본 프로젝트 생성 |
| `maha project validate` | `project.validate` | 0–1, schema·참조 검사 |
| `maha scene inspect` | `scene.inspect` | 1, 원본 조회 |
| `maha scene apply` | `scene.apply` | 1, 원자 편집 |
| `maha scripts check` | `scripts.check` | 0–1, 엔진 타입을 포함한 Luau 검사 |
| `maha build` | `build` | 0, 실제 C++ 빌드 |
| `maha play` | `play` | 1, Player 세션 시작 |
| `maha runtime snapshot` | `runtime.snapshot` | 1, 실행 상태 조회 |
| `maha runtime step` | `runtime.step` | 2, paused dev Player의 지정 tick 실행 |
| `maha runtime input` | `runtime.input` | 2, paused dev Player의 시험 입력 예약 |
| `maha capture` | `capture` | 1, 실제 GPU 화면 산출물 |
| `maha job status` | `job.status` | 0, 기존 작업 상태 조회 |
| `maha checkpoint create/restore` | `checkpoint.create`/`checkpoint.restore` | 1, 정상 원본 보존·복구 |
| `maha package` | `package` | 1, 초기 Windows 패키지; 5에서 출시 수준 확대 |

이 계약팩에는 이 17개 semantic command의 요청 형식이 있다. 완성형 에디터·자산 import·Steam 업로드 등 이후 명령은 해당 단계에서 계약 버전을 확장한다. stage 0부터 모든 명령이 이미 동작해야 한다는 뜻은 아니다. `capabilities`는 실제 구현된 명령만 반환해야 한다.

공통 CLI 표시는 `maha <command> --input request.json --json` 형태를 지원한다. argv는 shell 문자열 합성이 아닌 배열로 전달한다. stdout은 UTF-8 JSON/정의한 JSONL, 진행 로그는 stderr다. 큰 이미지·trace는 artifacts 경로와 실제 hash로 전달한다. 긴 작업은 기본 완료 대기, 명시적 async에서만 accepted와 job_id를 반환한다.

0–2단계에는 플레이 중 authoring 변경을 직접 주입하지 않는다. source/scene 변경은 후보 프로젝트 검사·후보 실행 후 Player 재시작으로 반영한다. runtime.step/input은 dev 빌드가 paused인 세션에서만 허용한다. snapshot.tick은 마지막으로 완료한 tick이며 초기값은 0이다. 첫 simulate는 tick 1이고, runtime.input.at_tick은 snapshot.tick보다 큰 미래 tick이어야 한다. step.expected_tick은 마지막 완료 tick과 비교하고 다르면 거부한다. 실행 중 ctx.tick은 처리 중인 tick, 초기 on_start의 ctx.tick은 0이다. 절대 tick k에 시작한 공격의 상대 phase_tick은 k에서 0이므로 상대 tick 0과 세션의 최초 완료 tick 0을 혼동하지 않는다. shipping에는 해당 제어 기능을 노출하지 않는다.

입력 action의 canonical 이름은 소문자 move/attack/dash/restart/look/pause다. move는 (전방,오른쪽) 성분의 길이 1 이하 2D 의도이며 look은 (yaw,pitch) **radians_per_tick** delta다. look을 이동처럼 normalize하지 않는다. 실제 mouse raw counts는 설정한 rad/count 감도로 변환하고, runtime.input으로 주는 look 값은 이미 radians이므로 감도를 다시 곱하지 않는다. 기본 감도는 0.0025rad/count다. 양수 yaw는 오른쪽, 양수 pitch는 아래로 본다. catch-up tick마다 같은 delta를 재사용하지 않는다. 버튼의 true/false는 유지 상태이며 pressed는 false→true transition tick에서만 참이다.

runtime.input의 pointer_ndc는 별도 선택 필드로 x 오른쪽·y 위의 [-1,1] 좌표다. actions 또는 pointer_ndc 중 하나 이상을 요구한다. 마지막 포인터 위치는 새 입력까지 유지된다. 이는 실제 viewport 포인터를 가상 입력으로 재현하는 계약이다.

## 5. 원자 편집과 오류

scene.apply의 operation은 create/delete/transform.set/component.property.set/reparent다. 배열 전체를 후보 복사본에 순서대로 적용하고 **전체 schema·의미 검사를 통과한 경우에만 한 번 commit**한다. 한 operation이라도 실패하면 원본과 revision은 바뀌지 않는다. component.property.set은 이미 존재하는 컴포넌트의 선언된 경로만 바꾸며 params 하위 경로도 해당 params schema를 따른다. component add/remove는 아직 지원하지 않는다.

request_id는 UUID다. 동일 ID+동일 payload는 영속 journal의 기존 결과를 반환하고, 동일 ID+다른 payload는 E_IDEMPOTENCY_MISMATCH다. 중복 조회는 revision 검사보다 먼저 수행한다. timeout은 실패 확정이 아니므로 기존 request/job 상태부터 확인한다.

scene.apply와 checkpoint.restore는 expected_revision을 요구한다. project_revision은 정수 0..2^53-1이며 실행 tick과 분리한다. commit 성공 시 1 증가하고 checkpoint 복원도 새 revision을 만든다. live Player는 session_id/tick/loaded_project_revision으로 식별한다.

응답 status는 accepted/succeeded/failed/cancelled다. revision 충돌은 failed와 E_REVISION_CONFLICT로 표현한다. accepted는 반드시 job_id를 포함하며 완료 성공이 아니다. revision_before/after는 실제 원본 변경 성공에 포함한다. diagnostics의 file/행/객체/tick/stack은 존재하는 정보만 채운다. 정적 검사 오류에 가짜 runtime stack을 만들지 않는다.

권장 오류: E_SCHEMA_INVALID, E_REFERENCE_MISSING, E_REVISION_CONFLICT, E_IDEMPOTENCY_MISMATCH, E_ENTITY_STALE, E_COMPONENT_MISSING, E_PROPERTY_UNKNOWN, E_SCRIPT_TYPE, E_SCRIPT_RUNTIME, E_STATE_INCOMPATIBLE, E_SESSION_NOT_PAUSED, E_TICK_CONFLICT, E_UNSUPPORTED_COMMAND. CLI exit는 0 성공/명시적 async 접수, 2 요청 오류, 3 충돌, 4 검사·빌드·실행 실패, 5 환경·연결 오류, 6 취소다.

## 6. Luau lifecycle와 native API

모듈은 `create(ctx) -> Behaviour`를 제공한다. ctx.self는 소유 객체, ctx.tick·fixed_dt·module_key는 읽기 전용이다.

- `on_start()`: 초기 생성 또는 상태를 복원한 새 인스턴스에서 한 번 실행한다.
- `on_fixed_update(dt)`: 프로토타입에서는 dt=1/60초다.
- `on_post_physics(tick,dt)`: 실제 물리 이동이 끝난 상태에서 공격 query와 hit 후보 수집을 수행한다.
- `on_event(topic,payload)`: callback 없이 subscribe한 주제만 전달받는다. 명시 callback을 준 경우 같은 subscription에 on_event도 호출하지 않는다.
- `on_end_tick(tick,dt)`: 고정한 이벤트 batch의 dispatch 후 실행한다. GameRules는 여기서 Luau Combat.resolveBatch를 호출한다.
- `on_stop(reason)`: 조회·구독 취소 등 정리만 수행한다. 새 상태 쓰기·게임 재시작·이벤트 발행은 허용하지 않는다.

active callback은 on_start/on_fixed_update/on_post_physics/on_event/on_end_tick 또는 등록 callback이다. 각 callback은 protected call로 실행하며 상태 변경·이벤트·이동 요청을 buffer에 기록한다. 정상 반환 후 적용하고 실패하면 그 callback의 미적용 변경을 폐기한다. 같은 callback의 read는 자신의 buffered writes를 본다. C++ crash·이미 진행된 물리 step·외부 파일 작업까지 rollback한다는 뜻은 아니다.

### 한 tick의 확정 순서

1. 입력을 고정하고 만료 timer callback을 실행한다.
2. on_fixed_update에서 현재 tick의 이동 의도를 만든다.
3. native 물리 step을 실행한다.
4. on_post_physics에서 완료된 물리 상태를 query하고 damage.request 등의 사건 후보를 발행한다.
5. 사건 목록을 안정된 batch로 고정하고 dispatch한다. GameRules의 단일 damage.request 구독이 Lua 메모리의 hit buffer에 모은다.
6. on_end_tick에서 GameRules의 Luau Combat.resolveBatch가 batch 시작 상태로 모든 후보의 피해 자격을 먼저 판단하고 합산한다. 모든 판단을 마친 뒤 HP·dead·결과 상태 변경을 한 callback buffer에 기록해 정상 반환 시 원자적으로 반영한다.
7. 애니메이션을 평가하고 렌더·진단 snapshot을 만든다.

batch dispatch 중 또는 그 후 발행된 새 사건은 다음 tick으로 넘긴다. 사망 상태는 현재 on_end_tick에 반영하지만 entity.died 알림은 다음 tick에 전달될 수 있다. 같은 tick의 상호 공격은 batch 시작 상태를 기준으로 함께 평가하므로 먼저 순회한 공격이 뒤 공격을 임의 취소하지 않는다. native는 generic phase hook과 사건 큐만 제공하며 전투 전용 해석 루프를 하드코딩하지 않는다.

v0.1 player/enemy 게임 구현에서는 각 actor의 on_fixed_update 진입 시 **기존 counter만 한 번 진행**한다. 이후 새 행동은 phase_tick=0과 duration/cooldown의 전체 값으로 설정하고 같은 tick에 다시 감소시키지 않는다. phase·무적·counter 변경은 초기 생성/복원과 pre 단계에서만 한다. post 단계는 hit_entity_ids 기록과 사건 발행만 수행하고, event/end 단계에서 actor가 판정 상태를 바꾸지 않는다. pre에서 확정한 eligibility는 post·event를 거쳐 GameRules end 처리까지 유지하며 HP/사망은 GameRules end의 단일 writer가 변경한다. timer는 의도를 예약할 수 있지만 actor counter와 eligibility를 직접 진행하지 않는다. 프로젝트 state_permissions가 해당 쓰기 범위를 제한하고 진단 trace로 tick당 진행 횟수와 단계 간 불변성을 확인한다. 이 규칙은 첫 게임의 Luau 구현 규칙이며 일반 native API에 전투 전용 제어 루프를 넣지 않는다.

physics와 navigation query는 on_fixed_update와 on_post_physics에서 모두 가능하다. pre query는 이전에 완료된 물리 상태, post query는 이번 물리 step을 완료한 상태를 읽으며 아직 적용되지 않은 이동 의도를 미리 관찰하지 않는다. pre의 Character 이동·회전 의도는 현재 tick, post의 의도는 다음 tick에 적용한다. 같은 객체·적용 tick에 여러 의도가 있으면 나중에 성공한 callback의 요청을 사용한다. 함수별 permitted_hooks는 api/game_api.json을 따른다.

`api/game_api.json`에 함수 29개를 정의한다. 상태 배열과 Vec3를 읽고 쓰는 read/write, 이벤트에 넣을 UUID를 얻는 world.id, 게임 규칙에서 진영을 판정하는 world.hasTag와 camera helper 두 개도 포함한다. config.read(field)는 **현재 ScriptBehaviour.params**를 읽고, params schema에서 module-specific literal-key overload를 만든다. 알 수 없는 key나 다른 타입으로 읽는 호출은 검사 오류다. 수치가 C++에 하드코딩된다고 가정하지 않는다.

### 대상 Entity와 모듈을 명시하는 상태 API

상태 주소는 (대상 Entity, 대상 module_key, field)다. 예를 들면 `ctx.state.getNumber(player, "player", "health")`, `ctx.state.setNumber(enemy, "enemy", "health", 75)`, `ctx.state.setString(enemy, "enemy", "phase", "dead")`처럼 호출한다. read/write/getString/setString도 같은 대상·moduleKey 인자를 받는다. 대상이 현재 World에 속하고 해당 ScriptBehaviour module_key를 소유하는지 native가 확인한다. moduleKey를 지정했다고 권한을 얻는 것은 아니다.

read/write는 schema에 선언한 scalar·배열·Vec3·UUID와 nullable UUID 전체를 지원한다. JSON null은 Luau nil로 읽고, nullable field에 nil을 쓰면 JSON null로 직렬화한다. 이는 field 삭제가 아니다. 선언되지 않은 field는 오류이고, 필수 field의 부재는 state 검증 오류이므로 nullable 값과 구분한다. 배열은 밀집 배열로 제한하고 원소 nil/구멍을 허용하지 않는다. 반환 값은 복사본이며 function/userdata를 state 값으로 저장하지 않는다. 모듈·field별 타입 overload가 nil 허용 여부를 검사한다.

호출자 identity는 현재 ScriptInstance에서 얻는다. project.script_modules의 state_permissions를 읽어 self/module 대상, field, hook을 검사하며 기본값은 거부다. player/enemy는 자신 상태를 읽고 pre에서 자신의 행동 상태를 수정하며 post에서는 hit_entity_ids만 기록한다. 자신의 초기 health 쓰기는 on_start에만 허용된다. GameRules는 player/enemy를 읽고 on_end_tick에서만 여러 대상의 health·phase·phase_tick을 변경한다. native accessor에 GameRules나 health라는 전투 규칙을 하드코딩하지 않고 프로젝트의 선언 규칙을 적용한다.

한 GameRules callback buffer에 서로 다른 target Entity의 변경을 함께 담을 수 있다. buffer key는 (검증된 handle,module_key,field)이고, commit 직전에 **모든 대상의 수명·모듈·권한·최종 상태**를 검사한 뒤 전부 적용하거나 전부 폐기한다. GameRules는 batch 시작 상태를 먼저 읽고 피해를 합산한 뒤 쓰기를 기록하므로 동시 타격이 순회 순서 때문에 취소되지 않는다. 자신의 buffered write를 다시 읽는 동작은 유지한다.

### 두 시점에서의 이동과 조준

`ctx.camera.moveDirection(move)`는 active camera의 지면 기준 forward/right를 이용해 수평 world-space Vec3를 반환한다. 입력 크기를 보존하며 zero input은 zero다. `ctx.camera.aimDirection(entity)`는 탑다운에서 pointer ray와 대상 발바닥 높이의 수평면 교점, 3인칭에서 camera aim의 지면 투영을 사용한다. 교점·투영이 실패하면 마지막 유효 방향, 초기에는 대상 facing을 사용한다.

native standard camera controller가 orbit과 충돌을 소유한다. fixed hook 전에 입력과 yaw/pitch·지면 basis·pointer snapshot을 확정하고, 물리 이후 camera collision position을 갱신하되 같은 tick의 이동·조준 basis를 중간에 바꾸지 않는다. camera helper는 pre/post에서 동일한 고정 basis를 사용한다. Camera.mode는 원본 설정이며 0–2단계에서는 변경 후 재시작한다.

damage.request는 native가 payload 검사·큐잉만 한다. **GameRules 구독 하나가 후보를 수집하고 GameRules.on_end_tick의 Lua Combat.resolveBatch가 대상·무적·중복·피해·체력·사망을 처리한다.** player/enemy 구독이 추가로 HP를 차감하지 않는다. 공격자는 attack_serial별 hit_entity_ids를 관리한다. GameRules hit buffer는 매 batch 비우는 임시 Lua 메모리이며 저장 state나 native 전투 queue가 아니다. native가 UUID 객체 참조를 관리하지만 승리 조건과 전투 규칙은 Luau에 남긴다.

결과는 이번 batch의 최종 상태로 계산한다. player가 dead면 defeat가 우선이고, 그렇지 않은 상태에서 모든 적이 dead면 victory, 나머지는 playing이다. 같은 tick에 양쪽이 죽어도 defeat다. GameRules가 모든 대상의 최종 상태와 game_rules.result 및 ctx.game.setResult 요청을 같은 callback buffer에 담는다.

navigation.findPath는 단층 시험장용 2D grid A*와 capsule clear-path 검사다. 기본 최대 node expansion 4096, 출력 점 256. PathResult는 complete/partial/unreachable, grid_revision, truncated와 필요 시 reason을 반환한다. 다층 navmesh나 동적 군중 회피를 이미 지원하는 계약이 아니다.

## 7. 타입 검사와 재적용

0–1단계는 고정 Luau revision의 VM/Compiler/Analysis를 함께 빌드하고, 프로젝트 module resolver·native Entity/Vec3 타입·ctx 구조·params/state overload를 Analysis frontend에 등록한다. `maha scripts check`는 이 환경으로 strict 분석을 실행한다. 빈 타입 파일이나 일반 CLI 호출만으로 native API가 자동 인식된다고 가정하지 않는다. unknown config key와 잘못된 타입을 넣은 음성 예제가 실행 전에 실패해야 한다.

3단계는 같은 metadata에서 바인딩 등록·타입 정의·명령 schema·문서를 생성하고 선언/구현 불일치를 검사한다. 핫 리로드는 module revision과 state_schema_version을 비교하고 선언한 상태만 보존한다. 이전 scope의 timer·subscription·coroutine은 정리한다. 단순 코드 변경이라도 모든 실행 위치와 closure를 그대로 이전하는 기능은 아니다.

## 8. 예시 수치와 검증 상태

player 기본값은 체력 100, 이동 5m/s, 대시 20m/s×12tick=이상적 자유 이동 4m, 대시 cooldown 42tick, 무적 6tick, 공격 startup/active/recovery=9/6/15tick, 피해 25다. 충돌 시 실제 대시 이동 거리는 줄어든다. enemy는 체력 100, 이동 2.5m/s, 피해 10, 공격 startup/active/recovery=30/6/54tick, 공격 진입 범위 1.7m, 감지 10m·이탈 12m다. 이 값들은 조정 가능한 fixture 기본안이다. player는 phase=`attack` 안에서 phase_tick 0..8 준비, 9..14 활성, 15..29 회복을 구분하며 enum을 늘리지 않는다. enemy는 phase=`attack`의 0..29 준비·30..35 활성 이후 phase=`recover`로 바뀌고 0..53을 회복에 사용한다. 구간은 [시작,끝) 규칙을 따른다.

현재 12개 schema의 문법·메타스키마와 11개 예시를 검사했다. 잘못된 zero scale, expected_revision 누락, accepted의 job_id 누락은 거부됨을 확인했다. `examples/manifest.json`은 실제 예시 파일의 hash를 기록한 **contract_fixture/not_built** manifest다. VM/compiler revision의 TO_BE_PINNED와 engine_build_id NOT_BUILT를 실제 package에 사용하면 안 된다. 실제 package는 해당 revision과 실행 파일·VM·바이트코드·자산·라이선스 목록을 채우고 clean Windows 검사를 통과해야 한다.

예시 프로젝트는 향후 구현할 scripts/player.luau, scripts/enemy.luau, scripts/game_rules.luau를 참조한다. 이 계약팩에는 엔진·게임 소스 실행 구현이 없으므로 파일 존재까지 포함한 project validate 및 플레이가 지금 성공한다고 주장하지 않는다.

## 공식 근거

기술 사실과 본 문서의 설계 결정은 구분한다. 아래 문서는 제공 기능의 근거이며 마하엔진 API가 이미 구현됐다는 근거가 아니다.

- [Luau 공식 저장소](https://github.com/luau-lang/luau): VM, Compiler, Analysis와 임베딩 구성.
- [Luau 타입 검사](https://luau.org/types/): 타입 추론·주석·검사 모드.
- [Luau C API](https://luau.org/api/): host의 VM·userdata·호출 연결.
- [Luau sandbox와 interrupt](https://luau.org/sandbox/): host가 직접 연결할 실행 제한과 native 호출의 한계.
- [JSON Schema 2020-12](https://json-schema.org/draft/2020-12): 사용 dialect와 validation vocabulary.
- [RFC 6902](https://www.rfc-editor.org/rfc/rfc6902): JSON Patch 연산. 본 계약은 게임 의미 명령을 별도로 정의한다.
- [Windows Named Pipes](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipes): 로컬 프로세스 통신 기반.
