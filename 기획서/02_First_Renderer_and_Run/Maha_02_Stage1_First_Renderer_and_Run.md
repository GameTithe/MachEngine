# 마하엔진 02. 첫 장면과 자체 렌더러

기존 1단계 / 구현 실행계획 v1.0 분할본 / 2026년 12월 9일

범위: DirectX 12 렌더러·장면·입력·이동·Windows 실행본. 원문 PDF 23–27쪽. 본문은 원문 그대로 유지했다.

공통 설계·전문 용어·공식 출처는 [공통 문서](../00_Common/Maha_Common_Architecture_and_Contracts.md)를 함께 읽는다. 기존 작업 ID와 단계 간 선행 조건은 유지한다.

---

## 단계 1-A. 진입조건과 구현 뼈대

**단계 목표:** 사용자가 코드 편집 없이 캐릭터의 이동 속도와 장면 배치를 바꾸고, 실제 화면과 독립 실행본으로 결과를 확인한다. 이 단계의 완료는 전투·물리·출시 기능 전체의 완료를 뜻하지 않는다. 아래 경로는 앞으로 구현할 저장소의 제안 경로이며, 작업 ID와 선행 관계는 `BACKLOG.json`을 따른다.

**진입조건:** G0가 통과했고, 고정 도구로 C++ 빌드·엔진 타입을 포함한 Luau 검사·실제 모델 API 연결이 재현된다. `doctor`, command journal, 프로젝트 schema, 원본 revision과 오류 응답을 사용할 수 있어야 한다. 환경이 다른 PC에서는 먼저 `doctor` 결과를 갱신한다.

구현은 두 갈래로 시작한다. 플랫폼 쪽은 창·입력·시간에서 DX12로 진행하고, 데이터 쪽은 World·자산 ID에서 원자 편집으로 진행한다. 두 갈래가 준비되면 장면을 렌더하고 Luau 행동을 연결한다. 처음부터 큰 범용 에디터를 만들지 않고, 실제 객체와 화면이 생길 때마다 같은 CommandService로 확인한다.

| 작업 | 선행 | 구현·산출물 | 통과 증거 |
|---|---|---|---|
| S1-01 | S0-07 | `engine/platform`: Win32 메시지·focus·resize. `engine/runtime/time`: 60Hz accumulator와 tick 입력. | 시작·종료·Alt-Tab 로그. focus 상실 후 키가 붙지 않고 edge가 한 tick에만 나타남. |
| S1-02 | S1-01 | `engine/render/d3d12`: device, direct queue, swapchain, 2개 FrameContext, fence·barrier·descriptor·지연 해제. | `reports/gpu_smoke/`: 실제 GPU 1,000프레임 및 resize 검사. DX12 ERROR/CORRUPTION 0. |
| S1-03 | S0-07 | `engine/world`, `engine/assets`: UUID, component registry, hierarchy, AssetId, 세대가 있는 runtime handle. | load-save-load의 의미 동일. 중복 ID·parent cycle·깨진 참조·stale handle 거부 기록. |
| S1-04 | S1-03, S0-06 | `engine/commands/scene`: 생성·삭제·변환·속성·parent 변경을 후보에 적용 후 한 번 commit. | 성공 revision +1. 실패 시 원본 hash 동일. checkpoint 복원도 새 revision 생성. |

### 입력·World·편집의 구현 규칙

입력 action은 프로젝트에 선언하고, 한 tick의 읽기는 모두 같은 값을 본다. `pressed`를 읽는 행위가 입력을 소비하지 않는다. 렌더 주기가 달라도 이동은 고정 tick으로 계산한다. 긴 정지 뒤 누적 시간을 무제한 처리하지 않도록 최대 catch-up 정책과 진단을 정의하고, headless 검사의 지정 tick 실행에는 벽시계 기반 시간 생략을 적용하지 않는다.

원본은 AuthoringWorld, 실행은 그 복사본인 PlayWorld다. 플레이 중 위치·체력·tick이 바뀌어도 원본 revision을 증가시키거나 자동 저장하지 않는다. runtime handle은 World epoch·index·generation을 확인하며, JSON에는 UUID를 사용한다. 부모 변환 갱신과 삭제 시 자식 처리 정책도 의미 검사에 포함한다.

`scene.apply`는 전체 연산을 후보에 적용한 뒤 schema·참조·계층·유한수 검사를 수행한다. 같은 request ID의 재시도는 journal에서 이전 결과를 먼저 찾는다. stale revision은 `E_REVISION_CONFLICT`로 돌려주고 최신 원본을 다시 읽게 한다. 일부 연산만 원본에 반영하는 경로를 만들지 않는다.

## 단계 1-B. GPU 수명, 장면 표시와 첫 Luau 행동

S1-02는 삼각형을 한 번 그리는 데서 끝내지 않는다. CPU가 다음 프레임을 준비하는 동안 GPU는 이전 명령을 실행할 수 있으므로, **fence는 자원 사용 완료를 확인하고 barrier는 자원의 접근 상태를 전환한다.** 두 역할을 별도로 구현한다. [R11][R12]

2개의 FrameContext마다 command allocator·upload 영역·임시 descriptor 구간·완료 fence를 둔다. 해당 fence가 끝나기 전에는 재사용하지 않는다. texture·buffer·PSO 교체와 해제는 마지막 사용 fence 뒤로 미룬다. descriptor 부족은 명시적 오류로 처리하며 사용 중인 구간을 덮어쓰지 않는다. [R13]

resize는 GPU 완료 대기 → back buffer 참조 해제 → ResizeBuffers → RTV·depth·관련 render target 재생성 순서다. 최소화로 크기가 0이면 draw와 resize를 보류하고 메시지·종료·복원은 계속 처리한다. device removed는 원인·마지막 제출 정보를 남기고 Player를 종료한다. 초기 버전에서 무중단 장치 복원을 성공 조건으로 넣지 않는다. [R14]

| 작업 | 선행 | 구현·산출물 | 통과 증거 |
|---|---|---|---|
| S1-05 | S1-02, S1-03 | `engine/render`, `engine/assets/import`: grid·cube·capsule, depth·카메라, 제한된 정적 glTF/GLB. `tests/fixtures/render`에 축·UV·면·색 장면. | 전면/후면·깊이·부모 변환·UV 기대 결과. 누락 자산과 미지원 필수 확장의 명시적 실패. |
| S1-06 | S1-01, S1-03, S0-04 | `engine/script`, `engine/runtime/character`, `scripts/player.luau`: typed Context·입력·params·이동 의도·lifecycle 연결. | 정상 이동 trace와 화면. unknown API/잘못된 params 타입을 실행 전에 거부. 검사 후 restart로 변경 적용. |

### 좌표와 자산을 함께 고정한다

월드는 X 전방·Y 오른쪽·Z 위, m·s·rad다. row-vector와 row-major를 사용하고 `local=S*R*T`, `childWorld=childLocal*parentWorld`, HLSL은 `row_major`와 `mul(v,M)`로 맞춘다. DirectXMath의 행렬 규약과 HLSL 저장 규약을 추측으로 섞지 않는다. [R04]

glTF의 RH·Y-up 좌표는 `(x,y,z) → (z,-x,y)`로 변환한다. 변환 행렬의 determinant가 음수이므로 winding과 tangent 부호도 계약대로 처리한다. quaternion·joint·inverse bind를 제각각 축 교환하지 않는다. S1에서는 정적 TRIANGLES, 기본 색·UV와 PNG/JPEG를 우선 지원하고, 실제 구현한 subset만 capabilities에 노출한다. 지원하지 않는 required extension은 즉시 실패한다. [R05]

검사 장면에는 앞/뒤에서 보는 한 삼각형, 비대칭 UV 그림, 부모에 회전·이동이 있는 자식, 깊이가 다른 겹친 도형, 0.18 linear 회색을 넣는다. 단순히 이미지가 생성됐다는 이유로 통과시키지 않고 기준 방향·색 변환·가림을 확인한다. 정적 mirrored asset은 import 변환의 parity 처리로 검증하고, 초기 physics entity와 그 부모는 단위 scale을 유지한다.

### 첫 이동의 범위

S1은 평면 시험장의 이동 요청과 Transform 반영까지 먼저 연결한다. 충돌·고속 대시·계단·다른 캐릭터 query의 완료 gate는 S2-02다. S1의 임시 평면 이동 backend를 충돌 지원으로 광고하지 않는다. S2에서 같은 motor 인터페이스에 **CharacterVirtual + 별도의 Character query proxy**를 연결하며, inner body를 동시에 생성하지 않는다. [R15][R16]

캐릭터 위치는 발바닥 기준을 처음부터 유지한다. 캡슐의 radius 0.35m·총 높이 1.8m·local offset [0,0,0.9]를 Collider가 소유하고 시각 메시에서도 offset을 중복 적용하지 않는다. S1~2의 source 변경은 검사 후 Player를 재시작한다. 상태 보존 reload는 S3에서 도입한다.

## 단계 1-C. 실행·관측·초기 패키지와 G1

마지막 통합은 AI의 성공 문장과 실제 게임의 성공을 구분하는 작업이다. DevHost가 CommandService와 로컬 Player 세션을 관리하고, AgentHost는 명령 결과·diff·로그를 남긴다. Player가 종료되더라도 작업 기록과 원본 프로젝트는 유지돼야 한다.

| 작업 | 선행 | 구현·산출물 | 통과 증거 |
|---|---|---|---|
| S1-07 | S1-04~06 | `apps/devhost`, `apps/player`: 로컬 IPC, 세션 시작·종료, snapshot·capture와 headless 경로. `captures/`, 세션 로그. | 실제 PNG와 실제 hash. session/tick/loaded revision 연결. Player 종료 후 기록 유지. 실행 상태가 원본을 덮어쓰지 않음. |
| S1-08 | S1-07 | `packages/first_play`, `reports/gates/G1.json`: 속도·배치 변경 데모와 초기 Windows 패키지. | 사용자 소스 편집 0. 재실행 뒤 변경 유지. 제작 API 키·Node·개발용 Luau CLI 없이 패키지 실행. |

### 실행 순서와 관측 계약

`maha project validate`와 `maha scripts check`를 통과한 revision으로 `maha play`를 시작한다. `runtime snapshot`은 session ID·tick·loaded revision·UUID 기반 상태를 반환한다. `capture`는 GPU의 실제 출력에서 PNG를 저장하고 크기·경로·hash를 응답한다. 파일이 없거나 readback이 실패하면 성공 artifact를 꾸며내지 않는다. 종료는 로컬 세션 제어와 Player 창 닫기로 검증하고, 공개 CLI에 새 명령을 추가하려면 command schema도 함께 확장한다.

S1의 고정 tick 이동 검사는 내부 test runner로 입력을 공급해 수행한다. 예를 들어 5m/s로 120tick 움직이면 10m 이동이 기대값이며, 30/60/144Hz 렌더 조건에서도 fixture 오차 범위 안에 들어야 한다. 공개 paused-session `runtime input/step` 제어는 S2의 계약에 따라 추가한다. headless 성공만으로 GPU·창·캡처 검사를 대체하지 않는다.

패키지는 실행 파일·필요한 런타임 의존성·고정 revision의 Luau VM/바이트코드·cooked 자산·manifest·라이선스를 포함한다. 실제 revision과 hash를 기록하고 `NOT_BUILT` 같은 계약 예시 값을 남기지 않는다. 플레이에 필요한 VM은 엔진과 함께 제공하므로 사용자가 별도 Luau를 설치하지 않는다. 개발 도구가 없는 별도 Windows 환경에서 실행하고 필요한 OS·driver·재배포 구성 요소는 manifest에 기록한다.

### G1 통과 조건

`T-WORLD-01`, `T-MOVE-01`, `T-RENDER-01/02`, `T-SCRIPT-02`, `T-ASSET-01`, `T-PACK-01`의 실제 결과를 연결한다. GPU 오류 0, 원자 편집, 타입 오류 사전 차단, 재시작 적용, 사용자 코드 편집 0, 독립 패키지 실행이 모두 증명돼야 한다. **1,000프레임·이동 오차·사용자 편집 0은 수용 목표이며 현재 달성 실적이 아니다.** 미실행 항목은 planned/blocked로 남긴다.

### 사용자가 해볼 데모

사용자는 “캐릭터 이동을 더 빠르게 하고 앞쪽에 상자 세 개를 배치해줘”라고 요청한다. AgentHost가 params·scene 변경을 준비하고 명령으로 commit한다. 검사 후 Player를 재시작하고, 사용자는 이동 변화와 상자 위치를 확인한다. 캡처와 snapshot은 같은 revision을 가리켜야 한다. S1에서는 상자 충돌을 완료 조건으로 넣지 않는다. 이어 “원래 속도로 돌려줘”를 요청해 새 revision으로 복구하고, 같은 프로젝트의 패키지를 실행한다.

**실패·복구:** 오류 후보는 폐기하고 마지막 정상 revision으로 실행한다. GPU 오류는 환경을 진단하고, 패키지 누락은 manifest로 확인한다. 복구 성공과 기능 완료를 구분한다.
