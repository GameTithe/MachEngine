# 마하엔진 구현 실행계획

## 프롬프트 제작부터 Windows와 Steam 출시까지

작성일: 2026년 12월 9일
문서 버전: v1.0. 기준 문서: 마하엔진 로드맵 v4.1

**목표는 실제 구현을 시작할 수 있는 계약과 작업 순서를 제공하는 것이다.** 엔진과 렌더러는 C++, 게임 플레이 로직은 Luau로 개발한다. 사용자는 요구와 플레이 결과를 전달하고 AI가 소스 수정·검사·빌드·실행을 맡는다.

이 실행계획은 0–7단계 전체를 다룬다. **0–2단계가 첫 플레이 가능한 프로토타입의 구현 범위**이며, 3단계부터 반복 제작 환경·화풍·완성 게임·Steam 출시로 확장한다. 문서 버전과 구현된 엔진 버전은 별개다. 이 문서의 명령·API·테스트는 구현할 계약이며 구현 완료를 뜻하지 않는다.

| 함께 제공하는 자료 | 사용 방법 |
| --- | --- |
| 이 PDF와 동일한 Markdown | 구조·역할·단계·완료 기준을 읽는다 |
| BACKLOG.json / BACKLOG.csv | 55개 작업의 의존성·산출물·수용 조건을 추적한다 |
| schemas / examples / api | 파일·명령·게임 API의 초기 계약을 구현한다 |
| tests / 구현 계약 문서 | 수치·오류·회귀 시나리오와 기술 경계를 확인한다 |
| START_HERE.md | 새 구현 세션에서 첫 작업 묶음을 시작한다 |

**완료 판정:** 문서 작성이나 컴파일 성공만으로 단계를 완료하지 않는다. 해당 단계의 실행·검사 증거가 같은 소스·엔진·프로젝트 버전을 가리켜야 한다. 현재 제공하는 팩의 작업과 실행 테스트 상태는 모두 planned다.

<!-- PAGEBREAK -->

## 문서 읽는 순서

이 문서는 전체 구현의 기준이다. 처음부터 모든 기능을 한 번에 구현하지 않고, 단계별 선행 작업과 완료 관문을 따라 실제 동작을 쌓는다. **첫 착수는 단계 0-A의 S0-01**, **첫 프로토타입 완성은 G2**, **실제 Steam 공개는 G6**다.

| 찾을 내용 | 해당 절 |
| --- | --- |
| 확정 요구·전체 범위 | 01–02 |
| 모듈·저장소·데이터·CLI | 03–09 |
| Luau·게임 API·렌더러·자산 | 10–13 |
| 전투 시험값·tick·물리·AI 흐름 | 14–17 |
| 개발 작업실 | 단계 0-A~C |
| 첫 화면과 첫 이동 | 단계 1-A~C |
| 첫 전투 프로토타입 | 단계 2-A~C |
| 매일 사용할 제작 도구 | 단계 3-A~C |
| PBR·툰 구현과 선택 | 단계 4-A~B |
| 완성 게임·저장·패키지 | 단계 5-A~C |
| Steam 검토·공개 / 지속 개발 | 단계 6-A~B / 단계 7 |
| 첫 구현 지시와 작업 순서 | 부록 A–B, START_HERE.md |
| 40개 검사 / 오류·미결정·용어 | 수용 검사 목록, 부록 C–F |

ZIP에는 55개 작업, JSON Schema 12개, JSON 예시 11개, Luau API 29개, 수용 검사 40개와 fixture 18개를 포함한다. AGENT_INTERFACE.md는 프롬프트 입력용 제작 CLI를, CONTRACTS.md는 게임 API와 명령을, RENDER_AND_ASSET_CONTRACTS.md는 수학·GPU·자산 세부 규칙을 다룬다.

PDF와 Markdown은 같은 본문이며, 변경 시 schema·예제·검사도 함께 갱신한다.

<!-- PAGEBREAK -->

## 01. 확정 요구와 구현 기본값

사용자 확정 요구는 개인용 우선, 엔진·게임 병행 개발, 수동 코드 편집 없는 제작, 3D 탑다운·3인칭 액션, Windows·Steam, 자체 엔진·렌더러, C++·Luau와 프런티어 모델 API다. 보조 라이브러리와 제작 도구는 사용할 수 있다.

| 구현을 시작할 기본값 | 선택 이유와 변경 경계 |
| --- | --- |
| Windows x64, C++23, DX12, HLSL | 첫 지원 환경을 고정. 다른 플랫폼은 별도 backend 작업 |
| CMake Presets, MSVC 14.52 계열 | C++23 지원과 재현 가능한 설정. 실제 패치·SDK·DXC는 G0에서 잠금 |
| Native CLI와 CommandService: C++ | 편집기·AI와 엔진 기능의 의미를 공유 |
| 제작 AgentHost: TypeScript strict, Node 26 LTS | API·작업 기록용 별도 프로세스. 출시 게임에는 포함하지 않음 |
| 자체 component registry | 객체 ID와 데이터 저장을 직접 소유. 처음부터 범용 객체 시스템을 만들지 않음 |
| Jolt 보조 물리, cgltf 자산 읽기 | 어댑터를 통해 사용. 엔진 API에 외부 타입 노출 금지 |
| 60Hz 고정 tick, 초기 단일 world writer | 게임 상태 쓰기 순서와 검사 재현성을 명확히 함 |

MSVC 최신 릴리스 문서는 14.52의 /std:c++23 지원을 명시한다. CMake Presets로 공통 설정을 보존하고 Node는 LTS 계열을 사용한다. 이 조합의 실제 동작은 대상 PC에서 확인한다. [R01, R02, R03]

최종 게임의 멀티플레이·기본 시점·분량·우선 화풍·최소 사양·가격은 별도 결정이다. 로컬 시험을 최종 싱글플레이 확정으로 해석하지 않는다. 기본값 변경은 사유와 영향받는 계약·테스트를 ADR에 함께 기록한다.

<!-- PAGEBREAK -->

## 02. 단계와 완료 관문

관문 G0–G7은 각 단계의 완료 검사 묶음이다. 단계는 날짜가 아니라 **동작하는 결과와 증거**로 통과한다. 뒤 단계에 들어간 작업도 선행 조건을 충족하면 병행할 수 있다.

| 단계 | 통과하면 실제로 가능한 일 | 핵심 증거 |
| --- | --- | --- |
| G0 개발 작업실 | API 에이전트가 코드·오류·빌드·복구를 처리 | 환경 잠금, 실제 API 수정·재개 기록 |
| G1 첫 플레이 | 자체 화면에서 Luau로 캐릭터 이동 | PNG·상태 snapshot·독립 패키지 |
| G2 첫 프로토타입 | 두 시점의 전투·승패·재시작과 프롬프트 수정 | 전투 시나리오·수동 코드0회 |
| G3 반복 제작 | 편집기·자산·reload·엔진 갱신을 매일 사용 | 연속 요청10건·상태 보존·복구 |
| G4 화면 방향 | 같은 게임의 PBR·툰을 비교하고 선택 | 동일 조건 캡처·기기별 측정 |
| G5 완성 게임 | 시작부터 끝까지 플레이·저장·재실행 | 전체 플레이·호환 저장·출시 후보 |
| G6 Steam 출시 | Steam에서 설치하고 실제 공개 | 검토 상태·공개 상태·설치 build ID |
| G7 지속 개발 | 첫 게임 업데이트와 다음 프로젝트 생성 | 이전 게임 회귀·재빌드·업데이트 |

**첫 구현 순서:** S0-01부터 시작한다. G0 전에는 작업 실행과 오류 복구를 확인하고, G1에서는 화면·게임 상태·CLI를 연결한다. G2에서는 하나의 게임으로 끝까지 플레이한다.

Steam 계정·상점 준비는 S6-01이라는 작업 번호를 쓰되 G2 이후부터 병행한다. API 예산과 투입 시간은 실제 작업 기록을 보고 산정하며 임의의 완료 주차를 약속하지 않는다.

<!-- PAGEBREAK -->

## 03. 프로세스와 모듈 책임

**Player는 게임 실행, AgentHost는 제작 작업을 담당한다.** Player가 실패해도 작업 기록과 복구 기능은 살아 있어야 한다. 초기에는 게임과 렌더 명령 기록을 같은 CPU 스레드에서 실행해도 되지만 GPU 비동기 자원 수명은 처음부터 관리한다.

| 모듈·프로세스 | 소유하는 기능 | 직접 의존할 대상 |
| --- | --- | --- |
| Core / Platform.Win32 | 수학·ID·진단 / 창·입력·파일·프로세스 | 표준·OS API |
| AssetCore | AssetId, CPU 자산, import 정보 | Core |
| World | entity·component·계층·선언 상태 | Core, AssetId |
| Physics / Animation | 충돌·motor / clip·pose | 공개 world 데이터·자산 |
| ScriptRuntime | Luau VM·검사·수명·타입 | GameServices, Luau |
| Runtime | tick 순서, 서비스 조립 | World·Physics·Script·Animation |
| Renderer.DX12 | 자체 GPU 자원·pass·명령 | RenderSnapshot·자산·Platform |
| CommandService | 의미 있는 편집·검증·revision | World·Asset 공개 API |
| DevHost / CLI / Editor | 로컬 제어 / 명령 / 제작 화면 | 같은 CommandService |
| AgentHost | 모델 API·작업 분류·수정·재개 | 명령 프로토콜·허용 도구 |
| Shipping Player | 실행·입력·게임·렌더링 | 제작 AgentHost에 의존하지 않음 |

Renderer는 World 컨테이너나 Luau VM을 직접 탐색하지 않는다. Runtime이 **읽기 전용 RenderSnapshot**으로 카메라·mesh·material·pose를 추출한다. World와 게임 규칙은 GPU 없는 검사에서도 실행할 수 있어야 한다.

<!-- PAGEBREAK -->

## 04. 저장소와 빌드 계약

| 경로 | 구현할 내용 |
| --- | --- |
| engine/core, platform | 공통 타입, 진단, 수학, Windows 연결 |
| engine/world, assets | component 저장소, 계층, 자산 ID·읽기 |
| engine/physics, animation | Jolt 어댑터, 캐릭터, clip·pose |
| engine/script, runtime | Luau·타입 검사·상태·tick 실행 |
| engine/render/d3d12 | 직접 만든 DX12 렌더러 |
| engine/commands | 편집 명령, revision, 후보 검증과 commit |
| apps/player, cli, devhost, editor | 실행 파일과 사용자 진입점 |
| tools/agent, codegen, cook | 제작용 TypeScript 실행기와 변환 도구 |
| games/first_action | 같은 프로젝트로 확장할 첫 게임 |
| schemas, api, tests, docs/decisions | 계약, 검증, 기술 결정 기록 |

CMake target은 MahaCore, MahaWorld, MahaScript, MahaRuntime, MahaRenderDX12, MahaCommands와 앱으로 나눈다. 순환 의존을 허용하지 않는다. Player가 Editor를 링크하지 않도록 빌드에서 검사한다.

예정 preset은 win-dev, win-tests, win-shipping이다. 각 preset에 compiler·SDK·구성·필수 옵션을 고정한다. 확장자는 MSVC 기본 추측에 맡기지 않고 C++23을 명시하며 필요한 기능을 smoke compile한다. CMake Presets는 프로젝트 설정과 개인 설정을 구분한다. [R02]

G0 산출물에는 정확한 도구 버전·패치·해시, 보조 부품의 tag/commit, 라이선스와 배포 포함 여부가 들어간다. floating main/latest를 재현 빌드의 입력으로 두지 않는다. 이 문서는 대상 PC에서 확인하지 않은 SDK 패치 번호를 임의로 만들지 않는다.

<!-- PAGEBREAK -->

## 05. 객체 정체성, 데이터와 시간

장면·저장은 **Persistent UUID**, 실행 중 참조는 **world epoch + index + generation**으로 구분한다. 이름과 배열 순서는 정체성이 아니다. 삭제하면 generation, world를 다시 만들면 epoch를 바꾼다. Luau에는 검증 가능한 Entity userdata를 주며 raw C++ 포인터를 저장 데이터로 노출하지 않는다.

초기 component는 Transform, MeshRenderer, Camera, CharacterMotor, Collider, Animator, ScriptBehaviour다. 타입별 sparse 저장소와 공개 handle API를 사용한다. 구조 변경은 tick 경계로 모으고 부모 cycle·중복 UUID·끊어진 AssetId를 거부한다.

| 상태 | 의미와 증가 조건 |
| --- | --- |
| project_revision | 원본 편집 commit 때만 증가. 복구도 새 번호 |
| session_id / world epoch | Player 실행·world 재생성 식별 |
| loaded_project_revision | 현재 실행이 읽은 원본 버전 |
| tick | 60Hz 게임 시간. 편집 revision과 독립 |
| engine/API/Luau 버전 | 실행과 스크립트의 호환 조합 |

AuthoringWorld는 원본이고 PlayWorld는 실행용 복사본이다. 플레이 중 위치·체력이 변해도 원본 장면에 자동 저장하지 않는다. 실행 상태를 원본으로 가져오는 기능은 명시적인 편집으로 추가한다.

렌더링이 느려지면 누적 시간을 최대 4 tick까지 따라잡는 제작 기본값을 둔다. 초과 시간은 기록하고 게임 시간을 임의로 한 번에 진행하지 않는다. 자동 검사에서는 wall clock을 무시하고 지정 tick 수를 실행한다. 고정 tick만으로 다른 플랫폼의 비트 동일 결과나 네트워크 rollback을 보장하지 않는다.

<!-- PAGEBREAK -->

## 06. 좌표와 단위 계약

마하 월드는 **+X 전방, +Y 오른쪽, +Z 위**인 왼손 좌표계를 기본값으로 한다. 뷰 공간은 +X 오른쪽, +Y 위, +Z 전방이다. 단위는 meter·second·radian, quaternion은 x,y,z,w다. UI의 degree는 API 경계에서 변환한다.

계산은 행벡터 v*M, 메모리는 row-major로 정한다. HLSL은 row_major와 mul(v,M)를 명시한다. **벡터를 곱하는 방향과 행렬 메모리 배치는 별개의 계약**이다. DirectXMath는 행벡터·row-major를 사용하며 LH·RH 함수를 모두 제공한다. [R04]

| 항목 | 규칙 |
| --- | --- |
| local / hierarchy | local=S*R*T, childWorld=childLocal*parentWorld |
| clip | position*world*view*projection |
| 초기 projection | near0.1m, far200m, vertical FOV60도, NDC depth[0,1] |
| depth | D32_FLOAT, clear1, LESS_EQUAL. reversed-Z는 별도 변경 |
| glTF/Jolt→마하 위치 | (x,y,z)→(z,-x,y), 역변환은 (-y,z,x) |
| 외부 행렬 | column식 B*M*B^-1 후 마하 row식으로 전치 |
| 회전·normal | 회전은 행렬 변환 후 quaternion 재추출. normal은 inverse-transpose |

glTF는 오른손 Y-up·meter 규격이다. [R05] 변환 B의 determinant는 -1이다. mesh bake 시 winding과 tangent 부호를 함께 처리하며 UV를 좌표계만 보고 뒤집지 않는다. Jolt의 각속도·토크는 축벡터이므로 det(B)*B로 변환한다.

축·비대칭 삼각형·부모 회전·bind pose fixture로 CPU와 GPU를 확인한다. 정확한 행렬과 수치 예제는 RENDER_AND_ASSET_CONTRACTS.md를 따른다.

<!-- PAGEBREAK -->

## 07. 파일 형식과 검증 경계

초기 원본 형식은 UTF-8 JSON이며 계약 dialect는 JSON Schema 2020-12다. JSON Schema는 데이터 구조를 기술하고 검사하는 규격이다. [R06] UUID 존재 여부, 부모 cycle, 자산 호환, 값의 물리적 의미는 엔진의 추가 의미 검사로 확인한다.

| 파일 계약 | 반드시 보존할 정보 |
| --- | --- |
| project | 프로젝트 ID, schema/API 버전, 시작 scene, 경로·실행 기본값 |
| scene | scene ID, UUID-keyed entities, component 구성, parent |
| script state | 모듈별 parameter와 상태 필드, 타입·기본값·저장/reload 정책 |
| command / reply | request ID, 명령·인자, revision, 상태, 진단·산출물 |
| asset / package manifest | 자산과 생성 도구, 파일·hash, 실행 의존성, 빌드 식별 |

상태와 parameter를 분리한다. 이동 속도·공격력은 조정할 parameter이고 HP·남은 cooldown·진행은 실행 상태다. 저장할 필드와 reload 때 보존할 필드를 각각 선언한다. 임의 Luau 함수·coroutine·C++ 포인터·VM 메모리 덤프는 저장하지 않는다.

장면의 Transform은 위치·정규화 quaternion·양의 scale을 갖는다. 캐릭터의 위치는 발 위치다. 물리 capsule 중심의 오프셋은 adapter가 담당한다. 초기 물리 캐릭터는 unit scale, mirror 처리가 필요한 정적 자산은 importer 계약을 따른다.

**구현 기준:** 부속 schemas와 examples가 필드·enum·required 항목의 정확한 원문이다. 예제의 ID는 fixture 식별자이며 실제 AppID·모델 키·배포 성공 결과가 아니다. 새 필드는 schema 버전과 migration·회귀 검사를 함께 추가한다.

<!-- PAGEBREAK -->

## 08. 명령 프로토콜과 트랜잭션

CLI·편집기·AI는 같은 의미의 명령을 호출한다. JSON 전체를 임의 덮어쓰는 대신 entity 생성·삭제, transform 변경, 선언 속성 변경, 재부모화를 구분한다. 배열 index를 객체 ID처럼 사용하지 않는다.

요청은 protocol_version, request_id, command와 args를 가진다. 프로젝트 쓰기에는 project_id와 expected_revision을 사용하고 실행 조회에는 session_id를 사용한다. 정확한 필드 조합은 command schema가 정한다. 응답은 accepted/succeeded/failed/cancelled를 구분한다.

### 같은 요청을 두 번 받았을 때

1. request_id를 먼저 조회한다. 같은 의미 payload면 기존 결과를 반환한다.
2. 같은 ID에 다른 payload면 E_IDEMPOTENCY_MISMATCH를 반환한다.
3. 새 요청일 때 expected_revision을 검사한다. 오래된 버전이면 conflict다.
4. 후보 복사본에 작업하고 schema·참조·Luau 검사를 수행한다.
5. 단일 writer가 immutable snapshot과 manifest를 기록한 뒤 active 상태를 전환한다.

멱등성은 재시도해도 효과가 중복되지 않는 성질이다. 타임아웃 뒤 새 ID로 같은 쓰기를 반복하지 않는다. 작업 상태 조회 또는 같은 ID의 재전송을 사용한다. 복구가 성공해도 원래 기능 요청이 성공한 것은 아니다.

여러 파일을 차례로 덮어쓰는 동작을 원자 commit으로 부르지 않는다. 시작 시 journal과 active manifest를 대조해 미완료 후보를 제외한다. 파일 flush·교체의 전원 장애 내구성은 구현 환경에서 검증한다. 빌드·Steam 업로드는 scene 편집 트랜잭션과 별도의 job이다.

<!-- PAGEBREAK -->

## 09. CLI와 실행 제어

maha는 개발용 명령 가칭이다. 실제 구현 전에는 아래 명령이 존재하지 않는다. 복잡한 값은 --input 파일로 전달하고 stdout은 UTF-8 JSON, 진행 로그는 stderr로 분리한다. 화면·trace는 경로·MIME·hash로 반환한다.

| 명령 그룹 | 구현해야 할 동작 |
| --- | --- |
| doctor / capabilities | 도구·GPU·버전, 지원 명령·게임 API 조회 |
| project create / validate | 프로젝트 생성, schema·참조·호환 검사 |
| scene inspect / apply | 원본 조회, 조건부 의미 편집 commit |
| scripts check | 프로젝트 resolver와 엔진 타입을 포함한 strict 검사 |
| build / play | native 빌드 / Player 실행과 session ID |
| runtime snapshot / step / input | 상태 조회 / 멈춘 개발 세션의 tick 실행·입력 주입 |
| capture / job status | 실제 화면 저장 / 중단된 작업 상태 확인 |
| checkpoint create / restore | 정상 원본 보존 / 새 revision으로 복구 |
| package | standalone 패키지와 manifest 생성 |

일반 작업은 완료를 기다리며 비동기는 accepted와 job ID만 반환한다. accepted를 구현 성공으로 표시하지 않는다. 종료 코드는 0 성공·명시적 접수, 2 요청 오류, 3 revision 충돌, 4 검사·빌드·실행 실패, 5 환경·연결, 6 취소를 기본으로 한다.

DevHost는 프로젝트별 명령 서비스를 유지한다. AgentHost는 CLI/JSONL을 호출하고 Player의 개발 제어는 사용자 로컬 Named Pipe로 연결한다. Windows는 Named Pipe로 프로세스 간 통신을 지원한다. [R07] 0–2단계 runtime 쓰기는 paused 세션의 테스트 입력에 한정하고 원본 변경은 검사 후 재시작한다. Shipping Player에는 제작 제어 채널을 기본 포함하지 않는다.

<!-- PAGEBREAK -->

## 10. Luau 실행과 상태 수명

Luau VM·컴파일러·분석기를 고정 버전으로 포함한다. 언어 구현은 독립 임베딩이 가능하며 제작 컴파일러와 배포 VM을 분리할 수 있다. [R08] C++ GameServices를 Luau Context로 연결하고 모든 Entity·AssetId·인자 타입을 검증한다.

**타입 파일만 생성하면 검사기가 엔진 API를 자동 이해하는 것은 아니다.** S0-04에서 Luau 분석기의 project module resolver와 native 타입 환경을 연결한다. S3-03에서 같은 명세로 바인딩 등록·타입·CLI schema·문서를 생성한다. 실제 native 기능 구현은 C++에 남는다.

| 수명 단계 | 계약 |
| --- | --- |
| 생성과 시작 | 모듈을 로드하고 Context·self·parameters·상태를 연결 |
| on_fixed_update | 입력·timer·게임 상태를 읽고 현재 tick 이동 의도를 기록 |
| on_post_physics | 실제 위치에서 공격 질의와 damage.request 발생 |
| on_event | 고정한 사건 묶음을 전달. GameRules는 hit 후보를 모음 |
| on_end_tick | GameRules가 피해 배치와 HP·사망을 한 callback에서 반영 |
| 정지와 교체 | 구독·timer·coroutine scope를 정리하고 handle 무효화 |

게임 스레드 하나가 VM과 World의 변경을 조정한다. callback의 상태 쓰기·이벤트·이동 요청은 작은 명령 버퍼에 기록하고 정상 종료 시 반영한다. 오류면 미적용 변경을 폐기하고 해당 behaviour를 정지해 진단한다. 이것이 C++ 충돌이나 이미 끝난 물리 step을 되돌리는 기능은 아니다.

strict 타입 검사와 별도로 API misuse·무한 루프·할당을 관측한다. Luau의 interrupt·메모리 관측을 연결하되 긴 native 호출의 즉시 중단은 보장하지 않는다. [R09, R10] watchdog 값과 성능 목표는 서로 구분해 설정한다.

<!-- PAGEBREAK -->

## 11. 게임 API와 게임 규칙의 경계

api/game_api.json은 구현할 함수명·인자·반환값·호출 단계의 기준이다. ctx는 현재 script instance가 받는 Context다. 아래는 역할 요약이며 정확한 타입과 오류 규칙은 부속 계약을 따른다.

| API 영역 | 제공할 기능 | 게임 로직의 책임 |
| --- | --- | --- |
| ctx.input | action 벡터·눌림 edge | 어떤 입력으로 행동할지 결정 |
| ctx.camera | 시점 기준 이동·조준 방향 | 행동에 사용할 방향 선택 |
| ctx.world | UUID resolve·위치 읽기 | 대상과 진행 조건 결정 |
| ctx.character | 원하는 속도·바라볼 방향 | 걷기·대시·회피 시점 결정 |
| ctx.physics | ray·sphere overlap·sweep | 공격 대상 선택·피해 규칙 |
| ctx.navigation | 제한된 시험장 grid 경로 | 추적·우회·도달 불가 반응 |
| ctx.config / ctx.state | 선언 parameter 읽기·상태 읽고 쓰기 | HP·cooldown·행동 상태 관리 |
| ctx.animation | clip 재생 요청 | 현재 행동에 맞는 clip 선택 |
| ctx.events / ctx.game | 사건·timer·취소·승패·재시작 | 전투 흐름과 게임 진행 |
| ctx.rng | seed와 stream에 따른 난수 | 드롭·행동 선택 등 게임 규칙 |

입력 edge는 읽을 때 소비하지 않는다. 같은 tick에서 여러 behaviour가 읽어도 같은 값이다. physics query는 중복 body를 Entity 기준으로 정리하고 결과 순서·개수 제한·잘림 여부를 명시한다.

**피해량·무적·공격 연계·승패는 Luau가 소유한다.** C++에 게임 전용 applyDamage 로직을 숨겨 둔 채 스크립트화됐다고 부르지 않는다. 대량 계산과 충돌·경로 질의는 C++에 두고, 측정상 필요한 최적화는 같은 공개 API를 유지하며 수행한다.

<!-- PAGEBREAK -->

## 12. 첫 렌더러의 실행 계약

초기 DX12는 direct queue 하나, FLIP_DISCARD swapchain 2개 buffer와 FrameContext 2개를 사용한다. SDR 출력 R8G8B8A8_UNORM, depth D32_FLOAT, sample count1을 기본으로 한다. 초반에는 복잡한 backend 공통화보다 자원 수명을 정확히 구현한다.

| 내부 구조 | 보존할 정보 |
| --- | --- |
| FrameContext | command allocator, upload arena, 임시 descriptor, 제출 fence |
| GpuResourceRecord | resource, 현재 state, 마지막 사용 fence, descriptor, 이름 |
| DeferredReleaseQueue | resource·descriptor·allocation과 해제 가능한 fence |
| ShaderKey / PsoKey | source/include·DXC·옵션 hash / shader·layout·attachment·상태 |
| RenderSnapshot | camera·mesh instance·material·light·pose 읽기 전용 데이터 |

프레임은 사용 슬롯의 fence 확인 → allocator/upload reset → 필요한 업로드·barrier → draw → backbuffer PRESENT → 제출·Present·Signal 순서로 기록한다. GPU가 쓰는 descriptor와 자원을 덮어쓰거나 해제하지 않는다. barrier는 GPU 사용 state를, fence는 완료 시점과 CPU 재사용을 다룬다. [R11, R12, R13]

resize는 요청을 모아 GPU 사용 완료 뒤 backbuffer 참조를 해제하고 ResizeBuffers·RTV·depth·viewport를 재생성한다. 크기0은 보류한다. DXGI의 ResizeBuffers에는 기존 참조 정리가 필요하다. [R14]

정확성 실행은 debug layer·필요한 GPU validation을 켜고 ERROR/CORRUPTION을 수집한다. 성능 실행에서는 검사 부하를 구분한다. 장치 제거는 원인·기기·마지막 작업을 남기고 Player를 종료하며 초기부터 완전한 무중단 복구를 요구하지 않는다.

<!-- PAGEBREAK -->

## 13. 자산과 애니메이션 계약

자산은 원본, import 설정, AssetId, 생성 도구와 hash, cooked artifact를 분리한다. 경로가 바뀌어도 ID를 유지한다. 파일을 읽는 parser 도입과 모든 자산 기능 지원은 다른 작업이다.

| 단계 | 처음 지원할 범위 |
| --- | --- |
| G1 정적 자산 | GLB/glTF TRIANGLES, position/normal/UV, u16/u32 index, PNG/JPEG, opaque baseColor |
| G2 캐릭터 | JOINTS_0/WEIGHTS_0, inverse bind, node 계층, LINEAR/STEP TRS clip |
| G2 제한 | 128 joints, 정점4 weights, in-place clip, 물리 캐릭터 unit scale |
| G3 확장 | 재import·의존 cache·mip·mesh 최적화·추가 지원표 |
| G4 재질 | PBR·툰에 필요한 normal·metallic/roughness·emissive 등 |

glTF의 필수 확장이 미지원이면 명시적으로 거부한다. URI는 지정한 프로젝트 자산 범위에서 해결한다. bone index·weight·buffer 범위와 finite 값을 검사하고, 미지원 interpolation을 잘못 재생하지 않는다. [R05]

CPU는 local TRS를 평가해 계층 global pose를 만들고 GPU는 skin palette로 변형한다. palette가 asset space인지 mesh-local인지 하나로 고정한다. bind pose와 한 관절90도 fixture에서 mesh transform 중복 적용과 inverse-bind 변환 누락을 검사한다.

첫 프로토타입은 motor가 이동을 소유하고 clip은 제자리 재생한다. root motion은 추출→충돌 적용→실제 이동량 반영 계약을 추가한 뒤 도입한다. 공격 판정 시계는 animation FPS가 아닌 fixed tick이다. 실패한 재import는 이전 정상 artifact와 참조를 보존한다.

<!-- PAGEBREAK -->

## 14. 첫 전투 프로토타입의 시험값

첫 프로젝트는 30m×30m 시험장, 로컬 플레이어1명, 적1종으로 검증한다. 이것은 최종 게임 장르·분량·멀티 여부를 제한하는 사양이 아니다. 반복 검사에 사용할 fixture이며 요청으로 바꾸면 기대 결과도 함께 갱신한다.

| 항목 | 초기 시험값 |
| --- | --- |
| tick / 단위 | 60Hz, meter·second·radian |
| 플레이어 | HP100, 걷기5m/s |
| capsule | 반경0.35m, 전체 높이1.8m, 발 위치 기준 |
| 지형 이동 | 경사45도 이하, 계단0.3m 이하, 중력9.81m/s² |
| 대시 | 20m/s, 12tick=0.2초, 평지 최대4m |
| 대시 cooldown·무적 | 42tick, 시작 tick 포함6tick의 [0,6) 구간 |
| 플레이어 공격 | 준비9tick, 판정6tick, 회복15tick, 피해25 |
| 적 | HP100, 이동2.5m/s, 감지10m·이탈12m |
| 적 공격 | 범위1.7m, 준비30tick·판정6tick·회복54tick, 피해10 |

대시 거리는 충돌 때문에 짧아질 수 있다. 이동·공격·무적 시간은 정수 tick으로 관리한다. 일반 속도·거리·수치의 범위 검사는 schema와 의미 검사로 수행한다.

입력 action 이름은 move, look, attack, dash, pause, restart로 통일한다. 기본 WASD·마우스·회피 키는 설정 파일로 매핑한다. 하드웨어 키코드를 Luau 전투에 직접 넣지 않는다. focus를 잃으면 눌림 상태를 비우며 제작 UI가 입력을 소비했는지도 구분한다.

<!-- PAGEBREAK -->

## 15. 상태 전이와 같은 tick의 전투

player의 attack은 phase_tick으로 준비 [0,9), 판정 [9,15), 회복 [15,30)을 구분하고 30에서 idle로 돌아간다. 초기에는 임의 취소를 허용하지 않는다. enemy는 attack의 준비 [0,30)·판정 [30,36) 뒤 recover [0,54)를 진행한다. 실제 phase enum은 state schema를 따른다.

### 한 tick의 처리 순서

1. 입력·camera basis를 확정하고 만료 timer를 처리한다.
2. on_fixed_update에서 상태·이동 의도를 반영한 뒤 physics를 진행한다.
3. on_post_physics에서 hit 후보를 발행한다. event batch를 고정·전달하고 GameRules가 후보를 모은다.
4. GameRules.on_end_tick의 Luau Combat.resolveBatch가 피해·HP·사망을 한 callback buffer로 commit한 뒤 animation·RenderSnapshot을 만든다.

**기존 counter는 pre에서 한 번 진행한다.** 그 tick에 시작한 행동은 age0·duration으로 설정하고 다시 감소시키지 않는다. actor의 phase·무적은 post/event/end까지 고정한다. GameRules는 모든 hit 유효성을 판단한 뒤 상태 쓰기를 시작한다.

같은 공격 serial과 대상 handle(epoch·index·generation)의 hit는 중복 제거한다. 판정6tick 또는 여러 hurtbox에 겹쳐도 대상당 피해1회, 서로 다른 두 대상에는 각각1회다. UUID는 같은 PlayWorld 안에서 재사용하지 않는다.

**동일 tick trade를 허용한다.** batch 시작 시 생존·무적 상태로 유효성을 결정하며 먼저 순회한 사망으로 확정 hit를 취소하지 않는다. HP는0 이상, 사망은1회다. 양쪽 사망은 player dead를 우선해 defeat, 아니면 적 전원 dead일 때 victory다.

dispatch 중·이후의 새 사건은 다음 tick으로 보낸다. HP·dead는 이번 end tick에 반영한다. snapshot.tick은 마지막 완료 tick(초기0), 첫 simulation은1이다. 행동의 상대 tick0는 절대 시작 k에 대한 경과0이다.

<!-- PAGEBREAK -->

## 16. 캐릭터, 경로와 카메라

Jolt는 C++ 충돌·강체 보조 라이브러리로 사용하고 PhysicsWorld·CharacterMotor는 마하 API로 감싼다. Jolt 타입과 BodyID를 scene·Luau·저장 계약에 노출하지 않는다. [R15]

CharacterVirtual과 별도 Character-layer kinematic query proxy를 한 Entity로 관리한다. 발 위치에서 capsule 중심까지 +Z0.9m이며 Jolt cylinder half height는0.55m다. inner body를 동시에 만들지 않는다. 가상 캐릭터 사이 blocking도 별도 연결한다. CharacterVirtual을 일반 rigid body처럼 자동 질의되는 대상으로 가정하지 않는다. [R16]

캐릭터 Collider의 is_trigger=false는 motor blocking 설정이고 별도 proxy의 Jolt IsSensor는 true다. 여러 Hurtbox는 자식 Entity로 표현하며 가장 가까운 CharacterMotor 조상을 피해 대상으로 반환한다. 해당 조상이 없으면 의미 검사 오류다.

| 용도 | 규칙 |
| --- | --- |
| 이동 blocking | WorldStatic·WorldDynamic·다른 캐릭터. 자기 collider 제외 |
| 공격 query | Character proxy와 Hurtbox를 Entity로 통합. 피해 중복은 Luau에서 제거 |
| 카메라 query | 카메라를 가리는 환경만 검사. 플레이어·trigger 제외 |
| 적 경로 | 시험장용 grid A*, cell0.5m. 최대4096 탐색 node·256 경로점 |

경로 grid는 capsule 여유·경사·단차를 고려한다. 다층·움직이는 지형·일반 navmesh 지원은 별도 기능이다. 완전/부분/도달 불가와 잘림을 반환하고 grid revision이 달라지면 경로를 다시 구한다. 적은 매 tick 전체 경로를 다시 탐색하지 않는다.

기본 camera controller는 C++ 서비스다. Luau는 ctx.camera의 이동·조준 방향 helper를 사용한다. 탑다운은 포인터 ray와 지면 교점, 3인칭은 yaw/pitch에서 방향을 만든다. 교점 실패는 마지막 유효 방향을 쓴다. physics 뒤 sphere cast로 시야 거리를 줄이고 해제 후 복귀한다. camera가 character 위치를 변경하지 않는다.

<!-- PAGEBREAK -->

## 17. AI 제작 작업의 실제 흐름

AgentHost는 모델 API가 호출할 도구를 실제 실행하고 결과를 전달한다. 모델의 도구 호출과 도구 실행은 구분되는 단계다. [R17] 공급자를 교체할 수 있는 adapter를 두되 첫 구현은 사용 가능한 한 공급자에서 실제 수정 루프를 끝까지 검증한다.

| 순서 | 작업과 남길 증거 |
| --- | --- |
| 1. 읽기 | capability·revision·관련 코드/상태·실행 결과 조회 |
| 2. 분류 | 데이터 / Luau / HLSL / C++·API 확장으로 변경 범위 결정 |
| 3. 후보 작성 | 격리 작업 공간에서 diff·변경 이유 작성 |
| 4. 정적 검사 | schema·참조·Luau 타입·native compile·필수 검사 |
| 5. 실행 확인 | headless 게임 상태와 필요한 실제 GPU 화면 확인 |
| 6. 반영 | 정상 후보 commit·재시작 또는 지원 reload |
| 7. 보고 | 결과·실패·남은 문제·화면·비용·revision 연결 |

초기에는 기존 API 코딩 도구로 최소 AgentHost를 만들고 자체 도구로 인계한다. 아직 없는 자체 CLI를 처음부터 호출해야만 bootstrap할 수 있는 순환 구조를 만들지 않는다.

API 키는 개발 사용자 설정·credential 저장 경로에서 주입한다. 프로젝트 소스·대화 로그·출시물에 넣지 않는다. 모델 ID·설정·토큰·재시도·시간·금액은 기록하되 현재 공급자 요율과 사용자 한도를 설정으로 받는다. 모델이 적은 비용 추정값을 실제 청구값으로 쓰지 않는다.

프로젝트 한 개의 commit은 단일 writer로 처리한다. 렌더·게임·도구 작업은 계약을 먼저 고정한 뒤 분리된 파일과 작업 공간에서 병행한다. 자동 검사 통과와 실제 요청의 완료를 별도로 판정한다.

<!-- PAGEBREAK -->

## 단계 0-A. 먼저 AI가 개발할 작업실을 만든다

**진입 조건:** Windows x64 개발 PC와 엔진 저장소를 사용할 수 있다. 첫 구현은 지금 사용하는 외부 API 코딩 도구로 시작할 수 있다. 마하 AgentHost가 아직 없어도 S0-01부터 진행한다.

처음 만들어야 하는 결과는 검은 게임 창보다 앞선 **재현 가능한 빌드와 오류 수정 루프**다. 엔진·게임 소스와 모델 호출 기록을 분리하고, 실패했을 때 어느 버전으로 돌아가야 하는지 알 수 있게 만든다.

| 작업·선행 | 실제 구현 | 완료할 산출물·검사 |
| --- | --- | --- |
| S0-01 / 없음 | toolchain 탐지, C++23 smoke compile, Debug·test·shipping preset | CMakePresets.json, toolchain.lock.json. 새 작업 공간에서 같은 configure/build |
| S0-02 / 01 | Result·Diagnostic, UUID·handle, 수학·basis 변환 | engine/core. 축·부모 변환·invalid handle·NaN 검사 |
| S0-03 / 02 | 요청/응답 parser와 doctor·capabilities, JSON stdout | apps/cli, engine/commands. 오류 입력도 안정된 코드·진단 |
| S0-04 / 02 | Luau VM/Compiler/Analysis, resolver·엔진 타입 환경 | engine/script, tools/scriptcheck. native 호출과 음성 타입 예제 |

S0-01에서 compiler·SDK·DXC·CMake·Node·Luau와 보조 부품을 정확한 버전 또는 commit으로 고정한다. 설치되지 않은 도구는 누락을 보고하고 설치·재검사한다. 프로젝트별 개인 경로와 공통 preset을 분리한다. [R01, R02]

S0-04는 작은 host에서 ctx.rng 같은 World 비의존 API 하나를 먼저 연결한다. 전체 게임 API metadata가 있어도 구현하지 않은 함수는 capabilities에서 사용 가능하다고 반환하지 않는다. 존재하지 않는 함수·잘못된 타입·문법 오류를 각각 구분해야 한다.

**실행 순서:** 01→02 뒤 03과04를 병행할 수 있다. 기본 오류 형식과 수학 계약을 먼저 고정하면 이후 renderer·physics가 서로 다른 좌표나 진단 형식을 만들지 않는다.

## 단계 0-B. API 실행기와 작업 복구

S0-05의 AgentHost는 TypeScript strict로 구현하고 **한 공급자의 실제 API 호출**부터 연결한다. 모델명을 소스에 박아 두지 않고 설정·사용 가능 기능으로 선택한다. 요청 수명은 queued→running→succeeded/failed/cancelled이고, 연결이 끊기면 기존 job을 조회해 이어 간다.

사용자 진입점은 개발 CLI의 `maha agent run --project project.json --prompt-file request.txt --json`이다. Native CLI가 별도 AgentHost를 실행하는 launcher이며 엔진 CommandService의 17개 semantic command와 구분한다. status/cancel도 run_id로 제공한다. 정확한 입력·출력은 AGENT_INTERFACE.md를 따른다.

| 작업·선행 | 실제 구현 | 완료할 산출물·검사 |
| --- | --- | --- |
| S0-05 / S0-03 | provider adapter, 파일 읽기·검색·patch·build 도구, usage 기록 | tools/agent, 작업 journal. 실제 API가 고의 C++ 오류 수정·빌드 |
| S0-06 / S0-03 | 단일 writer, 후보 snapshot, commit journal, checkpoint | transactions·checkpoint 저장소. 중복 요청·revision 충돌·중단 복구 |
| S0-07 / 04·05·06 | native/Luau 오류·API 취소·프로세스 재시작을 통합 검사 | reports/gates/G0.json과 같은 source revision |

도구는 schema 검사 후 exit code·진단·artifact를 반환한다. 경로를 정규화하고 프로세스 인수는 배열로 넘긴다. diff를 보존하며 API 오류는 유한 재시도·취소·작업 상태로 처리한다.

S0은 일반 파일 후보·journal을 구현하고 S1-04에서 scene 의미 검사를 연결한다. 정상본과 후보를 분리하고 편집·빌드·실행 결과를 각각 기록한다. 같은 request_id의 재전송은 중복 반영하지 않는다.

사용 기록에는 provider/model·usage·재시도·시간·요율을 남긴다. 미측정 비용은 estimate로 구분한다. 인증·예산 설정은 게임 소스 편집과 구분한다.

**복구 동작:** 후보 빌드 실패는 정상 엔진을 유지한다. commit 직전/직후 강제 종료는 journal을 읽어 미완료 후보 또는 완료된 결과로 일관되게 수렴해야 한다. 원본 복원도 새 revision으로 기록한다.

## 단계 0-C. G0 통과와 첫 인수 시연

G0는 다음 네 가지를 묶어 확인한다. 단순 mock API 응답으로는 실제 프런티어 모델 연동 검사를 대신할 수 없다. 인증을 아직 준비하지 않았다면 나머지 작업은 진행하고 API 실연 관문만 pending으로 남긴다.

| 인수 시연 | 기대 결과·증거 |
| --- | --- |
| “이 C++ 빌드 오류를 고쳐서 다시 빌드해.” | 실제 API 대화·diff·빌드 로그·종료 코드. 사용자 코드 편집0회 |
| “없는 Luau API를 쓴 오류를 찾아 고쳐.” | 파일/행·타입 진단, strict 검사와 VM smoke 결과 |
| 실행기를 중간에 종료하고 같은 요청 재개 | 기존 job·request ID를 찾아 중복 효과 없이 상태 보고 |
| 깨진 후보를 반영하려고 시도 | 정상본 유지. 실패 원인과 복구 revision을 구분해 보고 |

검사 파일은 tests/scenarios.json의 S0 사례를 실행기로 옮긴다. 현재 명세팩의 expected 문장은 **실제 검사기의 단언**으로 변환해야 한다. “잘 작동해 보인다”는 메시지나 생성된 테스트 이름만으로 통과하지 않는다.

Gate JSON은 gate ID, 결과, engine commit, project revision, 도구 잠금 hash, 수행 시각, 환경, 사례별 status, 진단, artifact 목록을 포함한다. 필수 사례가 미실행이면 G0는 passed가 될 수 없다. skipped는 통과와 다른 값이다.

**G0 종료 시 보유할 것:** 빌드 가능한 최소 C++ 저장소, 동작하는 CLI 뼈대, 임베딩한 Luau와 정확한 타입 검사, 실제 API 실행기, 중단 후 복구 가능한 변경 기록. 아직 3D 게임이나 완성된 에디터가 있어야 하는 단계는 아니다.

다음 작업은 S1-01의 창·입력·tick과 S1-02의 DX12 출력이다. 이때부터 G0가 만든 작업실로 엔진을 수정하고 검증한다.

<!-- PAGEBREAK -->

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

<!-- PAGEBREAK -->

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

<!-- PAGEBREAK -->

## 단계 3-A. 매일 쓸 제작 도구

**진입 조건:** G2 전투 게임과 회귀 시나리오가 있다. 이 단계는 새 기능을 계속 추가해도 기존 게임이 유지되는 제작 체계를 만든다. 사용자 UI와 CLI는 같은 편집 명령을 보낸다.

| 작업·선행 | 구현·모듈 | 완료 조건 |
| --- | --- | --- |
| S3-01 / S2-10 | Editor viewport·outliner·inspector·history·진단 | CLI와 GUI 편집 결과 동일. UI 입력과 게임 입력 분리 |
| S3-02 / S2-10 | import 설정, 자산 DB, 의존 cache와 cook | ID 유지. 관련 결과만 갱신. 손상 후보가 정상 자산 보존 |
| S3-03 / S2-10 | api·component metadata에서 등록·타입·schema·문서 생성 | C++ 구현과 공개 타입 불일치를 빌드에서 검출 |
| S3-04 / 02·03 | prefab 원본·instance·override·재부모화 | 원본 변경 후 override 보존, UUID·순환 참조 검사 |

편집기는 우선 scene 열기, entity 선택, transform·공개 parameter 수정, 실행·정지, AI 요청, 오류 위치, 변경 비교를 제공한다. 복잡한 시각 스크립트 편집기를 먼저 만들 필요는 없다. 프롬프트 요청이 어떤 파일과 객체를 바꿨는지 확인할 수 있어야 한다.

프리팹은 재사용할 객체 묶음의 원본이다. 인스턴스는 원본 ID와 자신만의 override를 가진다. 원본에서 삭제된 필드를 인스턴스가 override하는 경우 자동 유실시키지 않고 unresolved 진단과 선택을 남긴다. 복제할 때 런타임 handle을 복사하지 않는다.

API codegen은 기능 구현을 대신하지 않는다. schema에 적은 native 함수가 실제로 없으면 빌드가 실패해야 하고, 생성된 파일을 손으로 고쳐야만 일치하는 구조를 피한다. S0에서 수동으로 연결한 분석기 환경을 여기서 통합한다.

## 단계 3-B. 상태 보존 교체와 엔진 갱신

| 작업·선행 | 실행 순서 | 완료 증거 |
| --- | --- | --- |
| S3-05 / S3-03·S2-09 | 후보 묶음 분석·컴파일→상태 변환 검증→tick 경계 교체 | reload20회, 구독/timer 중복0, 실패 후보 미적용 |
| S3-06 / S3-02·S3-05 | 새 native 엔진 별도 빌드→프로젝트 복제 회귀→버전 전환 | 새 API 실제 호출·기존 게임 유지·정상 엔진 복귀 |
| S3-07 / 01·04·05·06 | 연속 변경10건·재검사·비용/사용자 개입 기록 | reports/gates/G3.json, 변경별 artifact |

Luau 교체는 전체 게임 스크립트 묶음 단위로 시작한다. 후보 VM은 외부 효과를 일으키지 않는 검증 모드로 준비한다. state schema가 호환되면 선언 필드만 옮기고 on_start를 호출한다. 이전 VM의 closure·timer·구독은 새 VM으로 복제하지 않는다.

activation 실패 때 이전 정상본을 보존하도록 교체 준비와 활성화를 구분한다. 선언 상태를 담을 수 없거나 필수 module이 바뀌면 restart가 필요하다고 반환한다. 실행 중인 native stack과 GPU 작업을 임의로 패치하는 기능을 이 단계의 Luau reload와 혼동하지 않는다.

shader 변경은 새 bytecode·PSO를 후보로 만든 뒤 성공한 프레임 경계에서 교체한다. 기존 PSO와 descriptor는 마지막 사용 fence가 지난 뒤 해제한다. native C++ 변경은 새 실행 파일로 빌드하고 Player를 재시작한다.

**성능 관측:** frame·pass GPU 시간, CPU tick·physics·script 시간, Luau allocation·GC, draw/triangle·메모리를 기록한다. 관측 시스템의 오버헤드를 별도 측정하고 release 측정과 debug validation 로그를 구분한다.

## 단계 3-C. G3 연속 제작10건의 정의

요청 열 개는 서로 다른 경로를 실제로 사용해야 한다. 쉬운 숫자 변경만 열 번 반복하면 엔진 확장과 복구를 검증하지 못한다. 아래 묶음을 첫 인수 세트로 제안한다.

| 요청 | 검증해야 할 경로 |
| --- | --- |
| 1 이동 속도 변경 / 2 적 공격 준비 조정 | parameter·Luau, 기존 시나리오 재실행 |
| 3 시험장 벽 추가 / 4 카메라 거리 변경 | 같은 scene command, 충돌·시야 회귀 |
| 5 모델 교체 / 6 텍스처 재import | AssetId·cache·실패 후보 보존 |
| 7 적 prefab 복제 / 8 HP 표시 개선 | instance ID·override·UI 입력 분리 |
| 9 기존 API에 없는 질의 기능 추가 | C++·metadata·Luau 타입·fixture 함께 추가 |
| 10 reload 가능한 행동 수정 | 선언 상태 유지와 오래된 scope 정리 |

요청마다 이전/이후 engine·project revision, 변경 파일, 기대 행동, 실제 검사 결과, screenshot, 모델 usage와 사용자 코드 편집 횟수를 남긴다. 중단·취소·실패·복구도 숨기지 않고 작업 상태로 기록한다.

G3 통과는 정한10건을 완료하고 필수 회귀를 유지했을 때다. native 기능 추가가 모두 사용자 소스 수정 없이 처리되어야 한다. 실패 후 복구만 된 요청은 다시 구현해야 완료로 센다.

이 시점에 엔진이 매일 쓸 수 있는 제작 도구가 된다. 다음 단계는 같은 게임·자산·카메라 조건으로 PBR과 툰 화면을 비교하고 우선 화풍과 목표 기기를 고정하는 일이다.

<!-- PAGEBREAK -->

## 단계 4-A. 공통 색·재질·조명·그림자 구현

**단계 목표:** 동일한 게임 장면을 PBR과 툰으로 실제 실행해 주력 화풍을 고를 근거를 만든다. 언리얼·젤다는 참고 방향이며 해당 제품 전체의 기술·아트 품질이 이미 확보됐다는 표현은 사용하지 않는다.

**진입조건:** G3의 연속 제작 검사가 통과했고 RenderSnapshot·자산 참조·재질 schema·스키닝·카메라·전투 fixture·변경 복구가 안정돼 있다. 특정 texture channel이나 shader 입력이 미구현이면 S4-01에서 capability를 추가한 후 활용한다. 한 화풍만을 위해 별도 World·물리·자산 수명 체계를 만들지 않는다.

구현 순서는 공통 HDR/재질 → PBR direct light → PBR 환경광이며, 공통 HDR이 완성되면 그림자 경로를 병행할 수 있다. 툰은 같은 geometry·light·shadow를 사용하고 명암 계산과 선택 윤곽선만 분기한다.

| 작업 | 선행 | 구현·산출물 | 통과 증거 |
|---|---|---|---|
| S4-01 | S3-07 | `engine/render/passes`, material schema: RGBA16F HDR·exposure·tonemap·linear SDR HUD·출력. `tests/fixtures/color`. | gamma 중복 0. 색 texture와 data texture 구분. 같은 노출로 재실행 가능. |
| S4-02 | S4-01 | `shaders/pbr`, `tools/assetcook/ibl`: GGX/Smith/Schlick direct BRDF 후 IBL·prefilter·BRDF LUT. | 금속/비금속·roughness chart, normal 방향, NaN/Inf·과한 에너지 검사. |
| S4-03 | S4-01 | `shaders/shadow`, shadow settings: 방향광 shadow map·PCF·bias. | 이동·경사·얇은 물체·그림자 범위 밖의 캡처와 이슈 기록. |
| S4-04 | S4-03 | `shaders/toon`, outline mask/settings: 명암 구간·shadow tint·하이라이트 형상·선택 윤곽선. | 탑다운·근접·이동에서 선 두께·떨림·실루엣·전투 가독성 확인. |

### 색 공간을 끝까지 하나로 연결한다

baseColor와 emissive texture의 RGB는 sRGB로 읽어 linear로 변환하고 alpha는 linear로 처리한다. metallic/roughness/normal은 색 변환 없이 데이터로 읽는다. glTF의 roughness는 G, metallic은 B 채널이며 import 값과 기본값을 보존한다. [R05]

패스 순서는 **Shadow → Opaque/Skinned Forward → 지원 Alpha/Transparent → Outline → Exposure/Tonemap → Linear SDR HUD → Output sRGB → Present**다. HDR 내부 조명 결과를 tonemap한 뒤 HUD를 linear SDR에서 합성하고, UNORM swapchain에 쓰기 직전에 sRGB encode를 한 번만 한다. shader encode와 sRGB RTV 자동 encode를 동시에 켜지 않는다.

0.18 linear 회색, emissive 강도, 반투명 가장자리, UI 기준색을 fixture로 둔다. 자동 노출은 비교를 흐릴 수 있으므로 초기 비교에서는 exposure와 tonemap을 고정한다. PBR·툰 모두 같은 output transform을 거친다.

### 재질과 그림자의 구체 범위

재질은 계약의 base color·metallic·roughness·normal·emissive·alpha mode·shadow flags를 검증한다. 툰의 bands 2~8, 정렬된 thresholds, shadow color, outline 폭·색도 같은 schema 경로를 사용한다. 새 필드는 등록·검사·명령 노출을 함께 추가한다. roughness 경계값의 shader 계산 보호와 원본 값 보존을 구분한다.

방향광 그림자는 현재 전장에 맞는 단일 shadow map과 PCF부터 완성한다. bias는 acne와 그림자 분리를 함께 확인해 조정한다. 실제 카메라 범위가 요구할 때만 cascade를 추가한다. TAA·SSR·DXR·mesh shader·대규모 가상 지오메트리는 이 단계의 필수 gate가 아니다.

## 단계 4-B. 비교·실측·G4 결정

화풍 비교는 같은 모델을 다른 shader로 한 장씩 보여주는 데서 끝내지 않는다. 같은 revision의 전투와 카메라 경로를 재생해 캐릭터·적·공격 예고·피격·배경이 얼마나 잘 구분되는지 확인한다. 돌·금속·피부·천과 실내외 장면을 포함하고, 화풍에 맞춰 텍스처·색·형상을 조정했다면 그 차이를 별도 manifest로 남긴다.

| 작업 | 선행 | 구현·산출물 | 통과 증거 |
|---|---|---|---|
| S4-05 | S4-02, S4-04 | `projects/style_compare`, `captures/styles`, 비교 profile: PBR/툰 정지·이동·전투 경로. | 같은 revision·카메라·빛·노출·game state를 가리키는 캡처와 manifest. gameplay 결과 유지. |
| S4-06 | S4-05 | `docs/decisions/art_and_performance`, `reports/gates/G4.json`: 화풍·기준 PC·benchmark·성능 gate 결정. | 실제 측정과 사용자 선택 기록. 주력 화풍을 하나 정해 후속 제작 범위를 고정. |

### 비교와 성능 측정의 실행 순서

1. 비교 scene·게임 revision·build·seed·입력·카메라 경로·빛·exposure를 잠근다. 두 화풍의 허용 차이는 style/material profile에 기록한다.
2. 정지 chart에서 색 공간·normal 방향·금속/roughness 경계·그림자·윤곽선 오류를 검사한다. 이어 탑다운과 3인칭에서 움직임과 전투 가독성을 확인한다.
3. validation을 켜서 GPU 기능 오류를 확인한다. 성능은 validation을 끈 Release에서 측정하고 두 결과를 섞지 않는다.
4. OS·CPU·GPU·driver·해상도·적 수·style·VSync·frame cap을 manifest에 고정한다. 20초 warmup 뒤 180초를 3회 측정한다.
5. 원시 frame-time과 CPU/GPU/Luau/GC 시간, p50/p95/p99, 50ms 초과 hitch, RAM/VRAM·로딩을 남긴다. Shadow·Forward·Outline·Tonemap 등 GPU pass별 시간도 기록해 병목의 원인을 찾는다.

1080p·60Hz는 **초기 제안 목표**다. 실제 기준 PC가 정해지기 전에는 달성·최소 사양으로 발표하지 않는다. 60Hz의 프레임 예산 약 16.67ms를 CPU·GPU 중 병목과 연결해 읽고, 평균만 좋고 p99가 나쁜 경우를 숨기지 않는다. 목표·측정값·검사 환경·판정은 결과 파일에서 서로 다른 필드로 기록한다. 실제 장치가 없으면 성능 gate는 blocked다.

### G4에서 확정할 결정

사용자는 실제 비교 장면을 보고 **주력 화풍 PBR 또는 툰**, 우선 카메라·기준 PC·해상도·대표 적 수를 고른다. 그 조건으로 CPU/GPU p95·p99, hitch·메모리 예산의 수용 기준을 확정한다. 사용하지 않는 화풍도 공통 기반을 깨지 않는 비교 preset으로 보존할 수 있지만, 이후 자산 제작과 품질 검수는 주력 화풍에 먼저 집중한다.

`T-STYLE-01`과 `T-PERF-01`에 캡처·조건 manifest·원시 timing·3회 summary·사용자 결정을 연결하면 G4를 통과한다. 선택이 미정이면 기능 비교는 완료해도 G4 전체는 대기 상태로 남긴다. 두 화풍의 픽셀 일치, 한 설정으로 모든 아트가 완성되는 결과, 다른 상용 엔진과의 전체 품질 동등성을 통과 조건으로 만들지 않는다.

### 실제 사용 데모와 실패·복구

사용자는 “같은 전투를 PBR과 툰으로 보여줘. 툰은 명암을 세 단계로 하고 선을 조금 얇게 해줘”라고 요청한다. AgentHost는 schema가 허용한 재질·style 값만 변경하고 검사·적용한다. 사용자는 같은 카메라 경로와 전투의 캡처·영상·성능 결과를 비교하고 주력 방향을 정한다.

shader compile·layout·PSO 생성이 실패하면 기존 정상 shader와 PSO를 유지하고 실패 후보·로그를 남긴다. 교체된 GPU 자원은 fence 완료 뒤 해제한다. [R11] 과도한 비용은 pass timing에 따라 그림자 범위·해상도·윤곽선·shader를 조정하고 동일 조건에서 재측정한다. 품질 오류를 benchmark 조건 변경으로 숨기지 않으며, 공통 색·깊이·수명 오류는 두 화풍에 같은 수정으로 반영한다.

<!-- PAGEBREAK -->

## 단계 5-A. 게임 범위와 플레이에 필요한 기능

**목표는 출시할 게임의 시작부터 종료까지를 연결하는 것이다.** 30×30m 시험장과 적 1종은 엔진 검증용이다. 최종 맵 크기, 적·무기 수, 플레이 시간은 S5-01에서 사용자가 정한다. 이 장의 작업·경로·수용 기준은 앞으로 구현할 명세이며, 구현 완료나 실측 결과가 아니다.

**진입 조건.** S3-07의 자연어 제작 흐름이 통과했고, 사용자가 필수 게임 경험을 설명할 수 있어야 한다. S4 작업과 콘텐츠 제작은 병행할 수 있지만, 출시 패키지 S5-05는 S4-06을 포함한 모든 선행 작업을 기다린다. 온라인 기능이 필요하면 이 시점 전에 별도 범위·저장·테스트 계획을 추가한다.

**구현 순서와 모듈.** 먼저 `games/first_action/docs/release_scope.md`에 시작 화면→플레이→승패/완료→재시작/종료의 흐름과 필수 콘텐츠를 쓴다. 이어 게임 UI·설정을 붙이고 오디오와 저장을 병행한다. UI는 action 입력을 사용하고 장면 전환은 Runtime이 조정한다. 게임 규칙·메뉴 동작은 Luau, 장치·파일 접근은 C++ 서비스가 맡는다. 사용자는 결과를 플레이하며 수정 요구를 말하고 AI가 코드·데이터를 바꾼다.

| 작업 | 선행 | 구현 | 완료 증거 |
|---|---|---|---|
| S5-01 | S3-07 | 필수/선택 콘텐츠, 전체 흐름, 저장 지점, 지원 입력을 확정한다. | 범위 문서와 콘텐츠별 완료 기준 |
| S5-02 | S5-01 | `games/first_action/ui`, 설정 schema, 입력 profile을 만든다. | 메뉴 탐색·focus·해상도·패드 재연결·설정 재시작 검사 |
| S5-03 | S5-01 | `engine/audio`에 장치·voice·BGM/SFX/UI bus와 장면 소유권을 만든다. | 재시작 후 중복 재생·잔존 voice 0, 장치 변경·음량 저장 기록 |
| S5-04 | S5-01, S3-05 | `engine/persistence`에 명시 상태 저장·순차 변환·원본 보호를 만든다. | A 저장→B 빌드 복원, 손상·미래 버전 거부 기록 |

Pause에서 멈출 simulation·animation·SFX와 계속 재생할 UI·BGM을 게임 설정으로 명시한다. 다른 장면의 voice와 event 구독을 종료하고, 화면 초점이 돌아왔다고 공격 입력이 자동 재발생하지 않도록 누름/뗌 상태를 정리한다. 입력 설정에 없는 패드 기능을 상점에 약속하지 않는다.

**이 페이지의 확인 데모.** 사용자가 메뉴에서 시작해 플레이하고, Pause에서 음량·화면·입력을 바꾼 뒤 재시작한다. AI에게 “회피 키와 효과음을 바꾸고 설정을 유지해 줘”라고 요청해 새 실행에서 확인한다. 미완성 콘텐츠는 범위 문서에 남기며 임시 시험장을 완성 게임으로 판정하지 않는다.

## 단계 5-B. 독립 패키지와 출시 후보

**구현 순서.** `win-shipping`으로 Player와 런타임을 빌드하고 자산·shader·Luau bytecode를 cook한다. `tools/cook`과 `maha package`는 고정 입력만 읽어 `packages/shipping/<build_id>/`를 만들고 파일 목록·hash·실행 의존성을 출력한다. 개발 PC에서는 잘 실행되더라도 이 패키지를 깨끗한 Windows 환경에서 다시 검사해야 한다.

| 작업 | 선행 | 구현 | 완료 증거 |
|---|---|---|---|
| S5-05 | S3-02, S4-06, S5-02~04 | Player·VM·자산·shader·필요 DLL·고지문을 패키징한다. | 독립 설치/실행 기록과 포함·제외 파일 보고서 |
| S5-06 | S5-05 | 전체 플레이, 저장, 로딩, 메모리·frame time·crash를 검사한다. | 플레이 영상/기록, 성능 분포, 결함 목록 |
| S5-07 | S5-06 | 소스·엔진/API/Luau·자산·도구·검사 결과를 RC에 연결한다. | `release_candidate.json`, `reports/gates/G5.json` |

패키지에는 제작 AgentHost·Node.js·compiler·Luau CLI·API 키·대화 기록이 필요하지 않아야 한다. Luau VM과 게임 실행에 필요한 코드는 Player에 포함하거나 함께 배포한다. 필요한 OS·GPU driver·런타임 DLL까지 사라진다는 뜻은 아니다. 실제 의존성을 manifest에 명시하고 필요한 재배포 구성 요소를 설치 검사에 포함한다.

**성능 검사:** 단계4-B의 고정 조건·20초 준비·180초×3회 절차를 출시 콘텐츠에서 반복한다. frame-time 분포·hitch·RAM/VRAM·로딩과 원시 기록을 `reports/performance/<run_id>/`에 남기고 G4의 실제 기준 기기·수용 한계로 판정한다.

### G5 통과 조건

- `T-SAVE-01/02`, `T-RELEASE-01`, `T-GAME-01`을 실제로 수행하고 증거를 남긴다. 테스트 40개 목록은 실행 결과가 아니다.
- 필수 콘텐츠의 시작~종료 흐름에서 진행 차단·저장 소실 결함이 0이고, 나머지 문제와 미달 성능을 기록한다.
- 깨끗한 Windows에서 제작 도구·제작 API 키 없이 실행하고 설정·진행을 저장한 뒤 재실행한다.
- RC와 동일한 소스·도구·자산으로 기능상 동등한 패키지를 재생성한다. 파일 hash까지 같은지는 별도 확인하며, 검증 없이 바이트 동일 빌드라고 부르지 않는다.

**실패·복구.** 패키지 누락은 manifest와 cook 경로부터, 성능 미달은 측정된 병목부터 수정한다. 저장 손상은 원본을 보존하고 정상본 복구를 검사한다. 수정하면 새 build ID로 영향 범위를 재검사하고 이전 RC를 덮어쓰지 않는다. **사용자 데모:** 다른 PC에 설치한 게임을 처음부터 끝까지 플레이하고 종료·재실행해 진행을 이어 간다.

## 단계 5-C. 저장·패키지 계약을 먼저 고정한다

**저장 대상은 선언된 게임 상태다.** 설정과 진행 파일을 분리한다. 현재 scriptstate schema와 별도로 출시 저장 envelope·서비스를 S5에서 구현한다. 초기 저장 경로는 `%LOCALAPPDATA%/<publisher_id>/<game_id>/` 아래 `settings.json`, `saves/<slot_id>.sav`로 제안한다. 실제 제품 식별자는 S5-01에서 고정한다. 설치 폴더에 쓰기 권한이 있다고 가정하지 않는다.

### 저장 envelope와 변환

`save_format_version`, `game_id`, `game_build_id`, `content_revision`, `saved_at`, `payload`, `payload_hash`를 저장한다. `payload_hash`는 정의된 payload 바이트에 계산해 우발적인 손상을 탐지하며 보안 서명으로 취급하지 않는다. 필드별 상태 schema를 통해 진행·인벤토리·persistent UUID·필요한 RNG 상태를 직렬화한다. runtime handle, C++ 포인터, Luau 함수·coroutine·실행 stack과 해당 tick의 hit buffer는 저장하지 않는다.

1. `on_end_tick`의 상태 commit이 끝난 일관된 tick 경계에서 저장 snapshot을 만든다. 임시 전투 이벤트가 다음 실행에 재생되지 않게 한다.
2. 파일 크기·형식·게임 ID·버전·hash·필드 범위를 검사한다. 더 높은 저장 버전은 명시적 오류로 거부하고 파일을 보존한다.
3. 지원하는 구버전만 `v1→v2→v3`처럼 순차 변환한다. 각 변환은 새 임시 데이터에 적용하고 최종 schema 검사를 통과한 뒤 사용한다.
4. 새 파일은 같은 저장 디렉터리의 임시 이름으로 쓰고 flush·닫기·재읽기 검증 후 교체한다. 검증된 이전 정상본을 백업으로 유지한다.

정전·강제 종료 시 모든 하드웨어에서 절대 무손실이라는 보장은 하지 않는다. `tests/fixtures/saves/`에 정상·구버전·손상·미래 버전과 쓰기 중단 사례를 만들고, 원본 hash 유지와 복구 선택을 확인한다. 지원하지 않는 데이터를 정상처럼 열거나 무조건 초기화해서 통과 처리하지 않는다.

### 패키지 manifest와 경계

| 기록 | 계약 |
|---|---|
| 빌드 입력 | source commit, `project_revision`, engine/API/Luau revision, compiler·SDK·DXC, cook 설정·자산 hash |
| 실행 파일 | Player·배포 DLL·bytecode·cooked shader/asset의 상대 경로, 크기, hash |
| 지원 환경 | Windows 범위, 실제 검증 GPU/driver, 필요한 재배포 구성 요소, 실행 인자 |
| 추적 정보 | build ID, 라이선스/고지, 알려진 문제, 검사 결과 경로, 서명 상태(사용할 경우) |

파일 허용 목록을 기준으로 패키징하고 `tools/agent`, 소스 디버그 도구, `.env`, 계정 설정·토큰·대화 기록을 제외한다. 심벌을 별도 보관한다면 게임 배포물과 분리하고 crash 분석에 같은 build ID를 사용한다. 설치 실행에 제작 서버가 연결될 필요는 없으며, 향후 게임 자체 온라인 기능을 추가하면 그 의존성을 별도로 명시한다.

<!-- PAGEBREAK -->

## 단계 6-A. 앱 준비, 업로드 미리보기, beta 설치

**진입 조건과 병행 작업.** S6-01은 G2 이후부터 시작할 수 있다. 사용자가 Steamworks 계정·게임명·가격·출시 의사를 정하고 실제 AppID를 연결한다. 아직 값이 없는 항목에는 가짜 ID를 채우지 않고 미결정으로 남긴다. 등록·대기·상점 검토·계정 권한과 실제 출시 가능 시점은 해당 계정의 현재 dashboard로 확인한다. [R18][R23]

**구현 순서.** `release/steam/`에 계정 비밀정보가 없는 VDF 템플릿·launch options·depot mapping을 둔다. AppID/DepotID와 후보 package hash를 연결하고 Preview를 먼저 실행한다. Preview는 업로드 없이 파일 목록과 설정을 검사하기 위한 단계다. 성공해도 플레이 검수나 Steam 공개가 끝난 것은 아니다. [R19]

| 작업 | 선행 | 구현 | 완료 증거 |
|---|---|---|---|
| S6-01 | S2-10 | 등록·권한·상점 자료·가격/기능·현재 대기조건을 정리한다. | `release_checklist.md`, 상점 초안 |
| S6-02 | S6-01, S5-05 | file mapping·실행 경로·필요 재배포 항목을 설정하고 Preview한다. | VDF, 파일 manifest, 제외 파일 보고서 |
| S6-03 | S6-02, S5-07 | 동결 RC를 검사할 beta에 올리고 Steam으로 설치한다. | Steam build ID, 접근 설정, 설치본 검사 |

**depot**는 Steam에 배포하는 파일 묶음이고 **branch**는 특정 build를 제공하는 채널이다. Beta라는 이름만 붙였다고 비공개가 되지는 않는다. 테스트 접근 범위와 필요한 제한을 명시적으로 설정하고 실제 다른 계정의 접근 결과를 확인한다. [R21]

`packages/shipping/<build_id>/`만 depot 입력으로 사용해 개발 파일 유입을 막는다. common redistributables는 실제 필요한 항목만 선택한다. DirectX 9용 재배포 항목을 DX12 렌더러의 요구사항과 혼동하지 않는다. OS·driver·DLL 조건은 clean Windows에서 확인한다. [R19][R22]

### beta 설치 검사와 실패 복구

`T-STEAM-01`은 업로드 성공 로그뿐 아니라 Steam 설치본의 전투·입력·화면·오디오·저장·재실행을 확인한다. 로컬 RC build ID↔package hash↔Steam build ID를 `release/steam/build_map.json`에 묶는다. 인증정보와 branch 비밀번호는 증거 문서에 넣지 않는다.

잘못된 mapping·실행 경로·누락 DLL은 beta에서 고치고 새 build로 다시 검사한다. 실패한 build를 default로 넘기지 않는다. 접근 제한 실패 시 beta를 비공개라고 보고하지 않고 실제 설정·접근 결과를 기록한다. **사용자 데모:** 개발 폴더를 열지 않고 Steam 라이브러리에서 설치·실행해 저장과 재실행까지 확인한다.

## 단계 6-B. 상점·검토·공개를 별도 상태로 관리한다

상점 검토와 build 검토, branch 전환과 최초 공개는 서로 다른 상태다. **상점 검토를 먼저 제출하고, beta 검사를 통과한 RC를 검토용 default branch에 배치한 뒤 build 검토를 제출한다.** Steam이 검토하는 build는 default의 build다. 첫 출시 전 앱의 default 설정이나 검토 완료가 최초 공개를 뜻하지 않는다. 이미 출시한 앱의 default 변경은 고객 업데이트에 영향을 주므로 별도 배포로 취급한다. [R18][R23]

| 작업 | 선행 | 구현 | 완료 증거 |
|---|---|---|---|
| S6-04 | S6-03 | 상점·설문을 점검하고 검토용 default 배치 후 build 검토·수정 요구를 처리한다. | 검토 대상 build ID, 검토 상태, 콘텐츠 출처 |
| S6-05 | S6-04 | 승인된 default build를 재확인하고 필요 최종 전환과 최초 공개를 수행한다. | 대상/시점 의사, 전환·공개 기록 |
| S6-06 | S6-05 | 공개 상점과 고객 설치 경로의 실제 build를 재검사한다. | 공개/설치 증거, `reports/gates/G6.json` |

### AI 사용과 상점 약속

Content Survey의 AI 항목은 플레이어가 소비하는 제작 콘텐츠와 실시간 생성 기능을 실제 배포물 기준으로 확인한다. 코드 작성 보조만 사용했는지, 그림·음성·서사·번역에도 AI 결과가 들어가는지, 플레이 중 생성 기능이 있는지를 구분한다. “AI로 코딩했으니 무조건 신고 제외”나 “엔진에 AI가 있으니 모두 실시간 생성”으로 단정하지 않는다. 현재 질문과 지침을 읽고 해당하는 내용으로 답한다. 실시간 생성이 있다면 요구되는 통제 방안도 검토한다. [R20]

상점의 화면·시스템 요구사항·컨트롤러 지원·게임 기능은 실제 설치본과 일치시킨다. 개발 예정 기능을 구현된 기능으로 기재하지 않는다. 검토에서 수정 요구가 나오면 RC와 검토 자료의 관계를 갱신하고 필요한 재검사를 수행한다. [R23]

### 공개 전후의 게이트

- `T-STEAM-02/03`으로 upload, beta 할당, default 전환, review, public release 상태를 따로 기록한다. SteamPipe의 `SetLive`로 default 자동 전환·공개를 수행할 수 있다고 가정하지 않는다. [R19]
- 대상 AppID·RC/Steam build ID·공개 시점에 관한 사용자 의사를 확인한다. 이미 제공된 명확한 의사를 다시 묻지 않는다. 계정 인증 등 직접 수행할 수 없는 단계가 있을 때만 정확한 필요 작업을 안내한다.
- dashboard의 현재 조건·권한·검토 상태를 만족한 뒤 현행 공개 절차를 수행한다. 일정·수수료·대기일을 이 계획서의 고정 숫자로 판단하지 않는다. [R18]
- 공개된 상점과 고객이 설치한 build를 확인한다. 업로드 완료나 검토 승인 화면만으로 G6를 통과시키지 않는다.

**실패·복구.** 공개 전에는 후보를 수정해 재검토한다. 공개 후 문제는 마지막 정상 build와 현재 저장 호환성을 함께 확인한 뒤 교체한다. 새 저장을 읽지 못하는 구버전으로 무조건 되돌리지 않는다. **사용자 데모:** 공개 상점에서 확인한 제품을 실제 고객 경로로 설치하고, 검수한 build ID와 일치하는 게임을 실행한다. 이후 문의·crash 수집·업데이트 안내 경로를 기록한다.

<!-- PAGEBREAK -->

## 단계 7. 출시한 게임을 보존하며 엔진을 확장한다

**목표:** 첫 게임 업데이트와 두 번째 프로젝트로 재사용을 확인한다. S7-01은 G5 이후 준비하고 S7-02는 G6와 버전 보존을 기다린다. 새 엔진을 출시 프로젝트에 자동 적용하지 않는다.

**구현:** `projects/<game_id>/version.lock.json`에 engine/API/Luau/toolchain을, `compatibility/`에 저장 버전·회귀 fixture를 보존한다. 분리한 작업 공간에서 AI가 Luau·C++를 수정하고 이전 게임과 새 기능을 함께 검사한다.

| 작업 | 선행 | 구현 | 완료 증거 |
|---|---|---|---|
| S7-01 | S5-07 | 출시 입력·버전 pin·저장 corpus·지원 정책을 보존한다. | 새 개발 PC에서 재빌드/검사 기록 |
| S7-02 | S6-06, S7-01 | 분리된 작업 공간에서 첫 기능 업데이트를 만든다. | update candidate와 기존/새 기능 회귀 결과 |
| S7-03 | S7-02 | 신·구 build와 저장의 호환/복구 경로를 검사한다. | migration 결과와 배포·저장 복구 절차 |
| S7-04 | S7-03 | 업데이트를 배포하고 두 번째 프로젝트를 생성한다. | 공개 업데이트, 새 프로젝트 smoke, `G7.json` |

**저장과 코드의 복구를 구분한다.** B의 저장을 A가 읽지 못하면 원본을 보존하고 미래 버전 오류를 반환한다. 개발용 호환 snapshot과 실제 사용자 진행을 구분하며, 저장 실패를 감추려고 새 게임으로 덮어쓰지 않는다.

### G7 통과 조건과 확인 데모

T-UPGRADE-01로 이전 프로젝트·지원 저장·미래 버전 거부를 검사한다. 새 기능을 추가해도 전투·카메라·자산·저장을 유지해야 한다. 검수한 첫 게임 업데이트의 실제 배포 상태를 확인하고, 두 번째 프로젝트 생성 후 첫 게임의 고정 버전도 다시 빌드한다. 사용자는 요구·플레이 평가·배포 결정을 맡으며 소스는 AI가 수정한다.

<!-- PAGEBREAK -->

## 부록 A. 착수 순서와 작업 분할

**첫 요청은 S0-01 구현이다.** 도구체인과 저장소를 준비한 뒤 S0-02의 공통 계약을 만든다. 이후 CLI와 Luau를 병행하고, CLI가 준비되면 AgentHost와 복구를 병행한다. 각 작업의 전체 입력·산출물·수용 기준은 BACKLOG.json/CSV에 있다.

| 작업 흐름 | 순서와 병행 조건 |
| --- | --- |
| 개발 작업실 | S0-01→02→03/04, 03→05/06, 모두→07 |
| 첫 화면·데이터 | S1-01→02와 S1-03→04 병행, 이후05/06→07→08 |
| 첫 전투 | S2-01→02/03, 이후04/05/07 병행.05→06, 모두→08→09→10 |
| 반복 제작 | S3-01/02/03 병행, 이후 prefab·reload·엔진 갱신→07 |
| 화면과 게임 | G3 이후 S4와 S5-01~04 병행. G4와 기능 완료 뒤 패키징 |
| Steam·업데이트 | S6-01은 G2 이후, S7-01은 G5 이후 준비 가능 |

화면·물리·게임·AgentHost를 서로 다른 작업 공간에서 개발할 수 있다. 단, World ID·좌표·JSON·API 변경은 먼저 합의한 계약을 갱신한다. 한 프로젝트의 최종 commit은 단일 writer로 처리한다. 같은 파일에 여러 AI가 동시에 적용하지 않는다.

작업은 planned→in_progress→blocked 또는 review→done으로 관리한다. 현재 delivered backlog는 모두 planned다. done에는 실제 변경 revision과 검사를 연결하고, 실패나 미실행 항목을 없던 것으로 만들지 않는다.

각 구현 세션은 “진입 조건 확인→단일 작업 묶음 구현→필수 검사→실행 증거→backlog 갱신” 순서다. C++ 컴파일·Luau 타입·화면·게임 규칙 중 영향받는 범위만 검사하되 해당 gate의 필수 검사는 생략하지 않는다.

**기간·API 비용 산정:** 첫 G0 작업 기록에서 실제 수정 시간·빌드 대기·API usage·재시도 횟수를 얻은 뒤 추정한다. 이 계획은 일정 보증이 아니라 의존성과 검증 가능한 결과를 제공한다. 사용자 판단이 필요한 항목과 환경 부족은 별도 blocked 이유로 남긴다.

<!-- PAGEBREAK -->

## 부록 B. 구현 AI에게 넘길 첫 지시문

아래 지시문과 구현 명세 ZIP을 같은 작업 공간에 제공하면 된다. 사용자는 코드를 쓰는 대신 실행할 PC와 저장소, 사용할 API 인증을 준비하고 결과를 확인한다.

> 마하엔진 구현 명세팩을 읽고 S0-01부터 시작해. 엔진과 렌더러는 C++, 게임 로직은 Luau이고 Windows x64·DX12가 첫 환경이다. 먼저 현재 파일과 도구를 검사하고 확인한 버전을 기록해. 기존 파일을 임의로 덮어쓰지 말고 작업을 분리해. BACKLOG.json의 선행 조건과 수용 기준을 따라 구현하고, 실제 실행한 검사와 실행하지 못한 검사를 구분해. 문서에 적힌 maha 명령이 이미 존재한다고 가정하지 마. 사용자에게 게임 소스 수정을 요구하지 말고 필요한 코드·타입·schema·검사를 함께 수정해. S0-01 결과를 확인한 뒤 가능한 다음 작업으로 이어가.

### 처음 제출받을 결과

1. 현재 Windows·compiler·SDK·CMake·DXC·Node·Luau 탐지 결과.
2. 저장소 구조와 CMakePresets.json, 실제 버전을 적은 잠금 파일.
3. 새 빌드 폴더에서 수행한 configure/build와 C++23 smoke 결과.
4. 변경 파일과 revision, 실패·차단 이유, 이어서 할 S0-02 작업.

프로토타입 계약 파일은 구현 저장소의 schemas/api/tests와 맞춰 넣는다. examples/project.json이 가리키는 Luau source와 GLB fixture는 구현 단계에서 만들어야 한다. 예제 JSON이 유효하다는 사실이 실행에 필요한 게임 파일까지 모두 있다는 뜻은 아니다.

### 구현 중 변경 원칙

새 API가 필요하면 metadata·native 구현·Luau 타입·fixture를 함께 추가한다. 계약의 기본값을 바꾸려면 이유와 영향을 적은 ADR을 남기고 기존 예제·검사 기대값도 갱신한다. 최종 게임의 요구가 아직 없다면 시험값을 최종 밸런스로 확정하지 않는다.

<!-- PAGEBREAK -->

## 수용 검사 목록 — 0–1단계: 작업실과 첫 실행

아래 사례는 구현 후 실행할 검사다. 전체 준비 조건·행동·기대값·증거·이식성 한계는 tests/scenarios.json에 있다. contract는 도구·데이터 계약, headless는 게임 상태, gpu는 실제 화면, manual은 사용자 경험, steam은 배포 경로 검사다.

| ID / 단계 | 수용할 동작 | 실행 종류 |
| --- | --- | --- |
| T-ENV-01 / G0 | 환경 진단과 누락 도구 안내 | contract |
| T-BUILD-01 / G0 | 고정 도구로 새 작업 폴더 빌드 | contract |
| T-SCRIPT-01 / G0 | Luau strict 오류와 AI 수정 | contract |
| T-CMD-01 / G0 | 동일 request_id의 중복 실행 방지 | contract |
| T-CMD-02 / G0 | stale project revision의 원자 거부 | contract |
| T-RECOVERY-01 / G0 | 작업 중단 후 재개 | contract |
| T-AGENT-01 / G0 | 실제 모델 연결과 API 실패 진단 | contract |
| T-WORLD-01 / G1 | 좌표·handle 수명·원본과 실행 상태 분리 | contract |
| T-MOVE-01 / G1 | 고정 tick 이동 거리 | headless |
| T-RENDER-01 / G1 | 창·깊이·resize·minimize | gpu |
| T-RENDER-02 / G1 | GPU 자원 수명과 frame context | gpu |
| T-SCRIPT-02 / G1 | Luau 변경을 검사 후 재시작 적용 | contract |
| T-ASSET-01 / G1 | 누락 자산의 명시적 실패 | contract |
| T-PACK-01 / G1 | 초기 Windows 패키지 실행 | gpu |

사례 ID는 안정적인 식별자다. 번호가 연속되지 않아도 누락을 뜻하지 않는다. 새 동작이 생기면 새 ID로 추가하고, 실제 미실행 결과는 planned 또는 blocked로 남긴다.

<!-- PAGEBREAK -->

## 수용 검사 목록 — 2단계: 첫 전투 프로토타입

아래 사례는 구현 후 실행할 검사다. 전체 준비 조건·행동·기대값·증거·이식성 한계는 tests/scenarios.json에 있다. contract는 도구·데이터 계약, headless는 게임 상태, gpu는 실제 화면, manual은 사용자 경험, steam은 배포 경로 검사다.

| ID / 단계 | 수용할 동작 | 실행 종류 |
| --- | --- | --- |
| T-COLLISION-01 / G2 | 고속 대시의 얇은 벽 관통 방지 | headless |
| T-COLLISION-02 / G2 | 계단과 경사 허용 경계 | headless |
| T-COMBAT-01 / G2 | 공격의 반개구간과 tick 경계 | headless |
| T-COMBAT-02 / G2 | 다중 hurtbox·다중 대상의 중복 피해 방지 | headless |
| T-COMBAT-04 / G2 | 대시 무적 구간과 쿨다운 | headless |
| T-COMBAT-05 / G2 | 동일 tick 상호 치명타 trade | headless |
| T-COMBAT-06 / G2 | 죽은 객체·stale handle의 후속 피해 거부 | headless |
| T-ENEMY-01 / G2 | 적의 추적·공격·회복 상태 | headless |
| T-RESTART-01 / G2 | 승패와 재시작20회 | headless |
| T-CAMERA-01 / G2 | 탑다운 조준과 3인칭 가림 | gpu |
| T-INPUT-01 / G2 | focus와 UI 입력 소유권 | manual |
| T-ANIM-01 / G2 | 스키닝 기준 pose와 전투 구간 | gpu |

사례 ID는 안정적인 식별자다. 번호가 연속되지 않아도 누락을 뜻하지 않는다. 새 동작이 생기면 새 ID로 추가하고, 실제 미실행 결과는 planned 또는 blocked로 남긴다.

상대 행동 tick0는 절대 시작 tick k에 대한 경과0이다. snapshot.tick은 마지막 완료 tick이며 초기0, 첫 simulation은1이다. 실제 입력 trace와 frame capture를 같은 session·revision에 연결한다.

<!-- PAGEBREAK -->

## 수용 검사 목록 — 3–7단계: 제작·완성·출시

아래 사례는 구현 후 실행할 검사다. 전체 준비 조건·행동·기대값·증거·이식성 한계는 tests/scenarios.json에 있다. contract는 도구·데이터 계약, headless는 게임 상태, gpu는 실제 화면, manual은 사용자 경험, steam은 배포 경로 검사다.

| ID / 단계 | 수용할 동작 | 실행 종류 |
| --- | --- | --- |
| T-EDIT-01 / G3 | 에디터·CLI 공통 상태와 undo | contract |
| T-RELOAD-01 / G3 | 상태 보존 reload20회와 callback 정리 | headless |
| T-RELOAD-02 / G3 | 오류 후보와 비호환 상태 구조 | contract |
| T-AI-01 / G3 | 연속 자연어 수정10건 | manual |
| T-STYLE-01 / G4 | 같은 게임의 PBR·툰 비교 | gpu |
| T-PERF-01 / G4 | 고정 조건의 성능 기준선 | gpu |
| T-SAVE-01 / G5 | 지원 저장 migration과 미래 버전 거부 | contract |
| T-SAVE-02 / G5 | 저장 중단과 손상 파일 복구 | contract |
| T-RELEASE-01 / G5 | 독립 Release 패키지와 누출 검사 | gpu |
| T-GAME-01 / G5 | 확정한 게임 전체 흐름 수용 검사 | manual |
| T-STEAM-01 / G6 | Steam preview·비공개 beta 설치 | steam |
| T-STEAM-02 / G6 | default 전환과 공개 상태 분리 | steam |
| T-STEAM-03 / G6 | 실제 출시 조건과 공개 후 설치 | steam |
| T-UPGRADE-01 / G7 | 이전 프로젝트·저장 호환과 복구 | contract |

사례 ID는 안정적인 식별자다. 번호가 연속되지 않아도 누락을 뜻하지 않는다. 새 동작이 생기면 새 ID로 추가하고, 실제 미실행 결과는 planned 또는 blocked로 남긴다.

18개 fixture는 장면·입력·수치·저장 corpus를 만들 생성 명세다. GLB·음원·저장 바이너리와 Windows 실행기는 이 팩의 산출물이 아니며 해당 구현 작업에서 만든다.

<!-- PAGEBREAK -->

## 부록 C. 증거와 오류 보고 규격

각 gate는 같은 입력 버전의 실제 결과를 묶어야 한다. 소스 diff, 빌드 로그, 상태 trace, screenshot이 서로 다른 실행본을 가리키면 검사 완료로 볼 수 없다.

| 증거 필드 | 기록 목적 |
| --- | --- |
| run_id / task_id / gate_id | 요청·작업·완료 관문 연결 |
| engine commit / API / Luau revision | 실행 기능과 bytecode 호환 조합 |
| project / loaded revision / session / tick | 원본과 실행 상태 구분 |
| fixture / seed / 입력 trace | 같은 상황의 재실행 |
| OS·CPU·GPU·driver·build preset | 환경과 측정 결과 해석 |
| status / exit code / diagnostics | 성공·실패·취소·차단 구분 |
| artifact path / MIME / size / hash | 실제 로그·PNG·패키지 확인 |

stdout JSON에는 존재하는 정보만 넣는다. 타입 검사에는 파일·행·열을, 게임 오류에는 Entity UUID·module·tick·script stack을, GPU 오류에는 resource 이름·state·fence·device 정보를 붙인다. 민감한 인증 값은 기록하지 않는다.

| 오류 묶음 | 구현할 대응 |
| --- | --- |
| E_SCHEMA_INVALID / E_REFERENCE_MISSING | 잘못된 필드·끊어진 참조를 수정하고 후보 재검사 |
| E_REVISION_CONFLICT / E_IDEMPOTENCY_MISMATCH | 현재 상태 재조회 또는 요청 충돌 해결 |
| E_ENTITY_STALE / E_COMPONENT_MISSING | 오래된 handle 또는 잘못된 대상 사용 진단 |
| E_SCRIPT_TYPE / E_SCRIPT_RUNTIME | 정적 오류와 실행 callback 오류를 구분 |
| E_SESSION_NOT_PAUSED / E_TICK_CONFLICT | 테스트 세션 상태를 다시 읽고 입력·step 재계획 |
| E_STATE_INCOMPATIBLE | migration 또는 명시적 재시작 필요 |
| E_UNSUPPORTED_COMMAND | 미구현 capability를 확장하거나 요청 수정 |

<!-- PAGEBREAK -->

## 부록 D. 사용자와 확정할 결정

아래 항목은 전체 작업을 지금 멈춰야 하는 질문이 아니다. 우선 제안 기본값으로 G0를 시작하고, 영향을 받는 단계 전에 결정한다.

| 결정 시점 | 정할 내용 | 결정이 필요한 이유 |
| --- | --- | --- |
| S0-01·05 | 개발 PC, 저장소, 사용 API·예산 | 실제 toolchain과 호출 가능 기능 검증 |
| S2-01 | 최종 싱글/협동/대전 여부 | 상태 권한·동기화·저장·전투 설계에 영향 |
| G2 이후 | 주 시점과 조작 취향 | 두 시점 prototype을 플레이한 뒤 우선순위 선택 |
| G4 | PBR/툰 주력, 목표 PC·해상도 | 실제 비교 화면과 측정으로 제작 품질·성능 기준 설정 |
| S5-01 | 맵·적·무기·진행·분량·패드 | 출시 게임 콘텐츠와 추가 API 작업 범위 확정 |
| S6-01~05 | 제품명·가격·AppID·출시 시점 | 계정·상점·배포 대상의 실제 결정 |

PBR과 툰은 둘 다 비교 경로를 만든다. 하나의 shader 스위치만으로 언리얼급 사실적 아트나 젤다의 미술 방향이 완성된다는 전제는 두지 않는다. 색·형태·조명·텍스처·애니메이션도 비교 결과에 맞춰 조정한다.

### 변경 비용이 큰 지점

좌표·단위·ID·저장 형식·게임 API는 많은 모듈이 함께 사용하므로 먼저 고정한다. UI 배치·시험장 색·시험용 피해량은 같은 명령으로 쉽게 바꿀 수 있다. 멀티플레이·거대한 월드·모드 지원·다중 플랫폼은 현재 범위에 실제 작업을 추가해야 한다.

초기엔 DXR·대규모 가상 지오메트리·고급 GI·범용 navmesh·root motion·네트워크 rollback을 필수로 넣지 않는다. 필요해지면 영향받는 코드·자산·테스트를 명시해 backlog를 늘린다. C++ 엔진을 AI가 고치는 경로는 이 확장을 가능하게 하기 위해 G0부터 만든다.

<!-- PAGEBREAK -->

## 부록 E. 전문 용어 — 실행과 제작

| 용어 | 마하엔진에서의 의미 |
| --- | --- |
| Runtime / Player | 만든 게임을 실제로 실행하는 코드·프로그램 |
| AgentHost | LLM API와 개발 도구를 연결하고 작업을 기록하는 제작 프로세스 |
| Binding | C++ 기능을 Luau에서 호출할 수 있게 잇는 코드 |
| Strict 타입 검사 | 잘못된 함수·인자·필드 사용을 실행 전에 찾는 검사 |
| Entity / Component | 게임 객체의 ID / 그 객체의 위치·카메라·스크립트 같은 데이터 |
| Handle / generation | 실행 객체 참조 / 삭제된 객체를 다시 잘못 가리키지 않게 하는 세대 값 |
| UUID / AssetId | 저장·편집·자산 참조에서 이름이나 순서 대신 쓰는 영속 ID |
| Fixed tick | 프레임 표시 속도와 별개로 일정 간격 진행하는 게임 계산 |
| Schema / 의미 검사 | 파일 구조 검사 / 참조·단위·물리 조건까지 확인하는 검사 |
| Revision / checkpoint | 원본의 변경 번호 / 복구할 수 있게 보존한 정상 상태 |
| Transaction / 원자성 | 여러 변경을 한 묶음으로 검증하고 전부 반영하거나 미반영 |
| Idempotency / 멱등성 | 같은 요청을 재전송해도 변경이 중복되지 않는 성질 |
| Hot reload | 실행 중 일부 코드를 교체하는 기능. 본 계획은 선언 상태만 이행 |
| Fixture / acceptance | 반복 검사에 쓰는 고정 조건 / 완료를 판정할 수용 조건 |
| Headless | 창·GPU 화면 없이 게임 상태를 검사하는 실행 방식 |
| ADR | 선택 이유와 영향 범위를 기록한 짧은 기술 결정 문서 |

게임 계산의 성공과 화면의 성공은 구분한다. headless 전투가 맞아도 shader·창·입력 focus·설치 문제가 남을 수 있어 실제 Player 검사를 함께 수행한다.

<!-- PAGEBREAK -->

## 부록 F. 전문 용어 — 렌더링과 배포

| 용어 | 쉬운 설명 |
| --- | --- |
| Renderer / HLSL | 장면을 GPU 화면으로 만드는 코드 / GPU에서 실행할 shader 언어 |
| PBR | 금속성·거칠기·빛 반사 규칙으로 재질을 표현하는 방식 |
| Toon | 명암 구간·색·하이라이트·윤곽선 등을 조정하는 양식화된 표현 |
| BRDF / IBL | 빛이 표면에서 반사되는 모델 / 주변 환경의 빛으로 조명하는 방식 |
| HDR / tonemap | 표시 범위보다 넓은 내부 밝기 / 그 밝기를 출력 화면 범위로 변환 |
| Linear / sRGB | 빛 계산용 색 값 / 화면·색 texture에 쓰는 비선형 표현 |
| Fence / barrier | GPU가 끝냈는지 확인 / GPU 자원의 접근 상태·순서 전환 |
| Descriptor / PSO | GPU가 자원에 접근하는 설명 / shader·출력·상태를 묶은 실행 설정 |
| Skinning / inverse bind | 관절로 mesh를 변형 / 기본 pose에서 관절 영향을 계산할 기준 변환 |
| glTF / GLB | 3D 장면·mesh·재질·애니메이션 교환 형식 / 그 binary 묶음 |
| Cook / cache | 원본을 게임용 형태로 변환 / 같은 입력의 변환 결과 재사용 |
| CharacterMotor / query proxy | 캐릭터의 충돌 이동 서비스 / 질의에서 찾도록 둔 대응 형상 |
| p95 / p99 / hitch | 느린 구간을 보는 시간 분포 / 눈에 띄는 긴 프레임 |
| RC / manifest | 검수를 마친 출시 후보 / 포함 파일·버전·hash의 목록 |
| Depot / branch / build ID | Steam 파일 묶음 / 배포 채널 / 업로드한 버전 식별자 |
| Migration | 이전 저장·데이터를 새 형식으로 읽도록 변환하는 절차 |

이 표는 본 문서의 용어 설명이다. 각 기술의 채택 버전과 실제 지원 기능은 toolchain lock·capabilities·검사 보고서를 기준으로 확인한다.

<!-- PAGEBREAK -->

## 공식 출처 1. 도구·언어·파일 형식

확인 기준일은 2026년 12월 9일이다. 아래 출처는 외부 기술의 기능·규약을 확인하는 자료다. 마하의 모듈·API·수치·작업 순서는 이 문서의 설계안이며 출처에서 제공한 완성 엔진이 아니다. 구현에서는 채택한 tag/commit에 맞는 문서와 실제 빌드 결과를 다시 연결한다.

- **[R01] Microsoft — MSVC 최신 변경.** [What's new for Microsoft C++](https://learn.microsoft.com/en-us/cpp/overview/what-s-new-for-msvc?view=msvc-180). 14.52 계열과 C++23 옵션 지원 확인. 실제 패치·SDK는 G0에서 잠근다.
- **[R02] CMake — Presets.** [cmake-presets manual](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html). 공통/개인 설정과 configure/build/test preset의 근거.
- **[R03] Node.js — Release schedule.** [Previous Releases](https://nodejs.org/en/about/previous-releases). 제작 AgentHost의 LTS 런타임 선택 근거. 출시 게임의 의존성으로 삼지 않는다.
- **[R04] Microsoft — DirectXMath.** [Getting started](https://learn.microsoft.com/en-us/windows/win32/dxmath/pg-xnamath-getting-started). row-major·행벡터와 LH/RH 함수 구분.
- **[R05] Khronos — glTF 2.0.** [glTF specification](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html). 좌표·단위·mesh·skin·animation·재질 형식의 원문.
- **[R06] JSON Schema — Draft 2020-12.** [Core specification](https://json-schema.org/draft/2020-12/json-schema-core). 구조 검증 dialect의 근거. 게임 의미 검사는 별도 구현한다.
- **[R07] Microsoft — Named Pipes.** [Windows IPC](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipes). 로컬 개발 프로세스 연결의 기반. 사용자 범위와 로컬 접근으로 구성한다.
- **[R08] Luau — 공식 구현.** [luau-lang/luau](https://github.com/luau-lang/luau). VM·Compiler·Analysis, 임베딩과 compiler/VM 배포 분리의 근거.
- **[R09] Luau — 타입 검사.** [Introduction to Luau types](https://luau.org/types/). strict 모드와 타입 검사 범위.
- **[R10] Luau — host API와 실행 제어.** [C API](https://luau.org/api/), [Sandbox and interrupts](https://luau.org/sandbox/). host 바인딩과 중단·격리의 경계.
- **[R11] Microsoft — GPU 수명.** [Fence-based resource management](https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management). fence 완료 시점과 upload 메모리 재사용.

<!-- PAGEBREAK -->

## 공식 출처 2. 렌더러·물리·API·Steam

- **[R12] Microsoft — Resource barriers.** [Resource state synchronization](https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12). 명시적 자원 state와 접근 동기화.
- **[R13] Microsoft — Descriptor heaps.** [Descriptor heaps](https://learn.microsoft.com/en-us/windows/win32/direct3d12/descriptor-heaps). GPU 자원 접근 설명의 관리.
- **[R14] Microsoft — Swapchain resize.** [IDXGISwapChain::ResizeBuffers](https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-resizebuffers). backbuffer 참조 해제와 재생성 조건.
- **[R15] Jolt — 공식 구현.** [JoltPhysics](https://github.com/jrouwe/JoltPhysics). C++ 물리·충돌 보조 기능. 마하의 렌더러·World를 대체하지 않는다.
- **[R16] Jolt — CharacterVirtual.** [Class](https://jrouwe.github.io/JoltPhysicsDocs/5.3.0/class_character_virtual.html), [Settings](https://jrouwe.github.io/JoltPhysicsDocs/5.3.0/class_character_virtual_settings.html). 가상 캐릭터의 질의 등록·inner body·캐릭터 충돌 연결. 5.3.0은 참조 문서 버전이며 최신 채택 버전을 확정한 값이 아니다.
- **[R17] Anthropic — Tool use.** [Tool use overview](https://platform.claude.com/docs/en/agents-and-tools/tool-use/overview). custom tool은 host 애플리케이션이 실행하고 결과를 반환하는 구조. 특정 공급자 고정 의무는 없다.
- **[R18] Valve — 공개 절차.** [Releasing on Steam](https://partner.steamgames.com/doc/store/releasing). 상점/빌드 준비와 최초 공개의 단계 구분. 현재 계정의 조건을 확인한다.
- **[R19] Valve — 업로드.** [Uploading to Steam](https://partner.steamgames.com/doc/sdk/uploading). SteamPipe·Preview·depot·SetLive 설정.
- **[R20] Valve — 콘텐츠 설문.** [Content Survey](https://partner.steamgames.com/doc/gettingstarted/contentsurvey). AI를 포함한 배포 콘텐츠와 생성 기능을 현재 설문에 맞춰 확인한다.
- **[R21] Valve — 배포 채널.** [Branches / Betas](https://partner.steamgames.com/doc/store/application/branches). default와 별도 branch의 의미, 접근 조건.
- **[R22] Valve — 재배포 구성 요소.** [Common Redistributables](https://partner.steamgames.com/doc/features/common_redist). 실제 실행 의존성의 선택과 설치 검사.
- **[R23] Valve — 검토 기준.** [Review Process](https://partner.steamgames.com/doc/store/review_process). 검토용 default build·상점 기능·설치·실행 확인.

이 계획서에 사용한 성능·일정 수치는 측정 결과가 아니라 표시된 시험값 또는 측정 절차다. 실제 제품·계정·도구 조건이 달라지면 해당 ADR·잠금 파일·검사 결과를 갱신한다.
