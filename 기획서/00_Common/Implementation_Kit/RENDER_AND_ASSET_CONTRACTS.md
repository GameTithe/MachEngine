# 마하엔진 렌더링과 자산 구현 계약

문서 버전: 1.0  
작성 기준: 2026-12-09  
상태: **착수용 구현 계약. 엔진 구현과 Windows GPU 실행 검증은 아직 수행하지 않았다.**

이 문서는 C++ 엔진·자체 렌더러·Luau 게임 로직이라는 확정 방향을 실제 구현에 연결한다. 필드, 단위, 오류, 처리 순서와 수용 검사는 이 구현 계획의 기본값이다. 바꾸려면 영향 받는 데이터·API·fixture를 함께 변경하고 결정 기록을 남긴다. 외부 라이브러리 버전은 실제 개발 환경에서 검사한 뒤 lock한다.

## 1. 모듈 경계와 등록 규칙

| 모듈 | 소유하는 것 | 외부로 내보내는 것 |
| --- | --- | --- |
| AssetCore | AssetId, 원본·설정·의존성, CPU 자산, cook manifest | 검증된 자산 데이터와 버전 |
| Physics | Jolt adapter, body·character 수명, layer/filter | 마하 Entity와 마하 좌표의 query 결과 |
| Animation | 스켈레톤, clip 평가, pose와 palette | 읽기 전용 pose/palette |
| RenderData | 카메라·draw item·light의 RenderSnapshot | World 내부 포인터가 없는 읽기 전용 snapshot |
| Renderer.DX12 | 자체 GPU resource·descriptor·pass·PSO·제출 | 화면, 캡처, 측정치, 구조화된 진단 |

World나 Luau에 `ID3D12Resource*`, Jolt `BodyID`, raw C++ pointer를 공개하지 않는다. Entity는 공통 계약의 `{world_epoch,index,generation}` 의미를 가진 검증 가능한 handle이며 저장에는 persistent UUID를 사용한다. 런타임 순서와 명령 응답 envelope는 공통 런타임 계약을 따른다.

등록 순서:

1. scene schema·asset 참조·컴포넌트 의미 검사를 통과한다.
2. 필요한 CPU asset과 cooked manifest를 준비한다.
3. physics shape·motor·query proxy를 생성하고 owner Entity를 연결한다.
4. shader/material layout을 확인한 뒤 GPU 업로드와 descriptor를 등록한다.
5. 모든 필수 의존성이 준비된 객체만 활성화한다. 실패 시 후보 객체를 정리하며 기존 정상 장면을 유지한다.

삭제는 tick 경계에서 게임 등록을 해제하고 physics 참조를 제거한다. GPU 자원은 마지막 사용 fence가 완료될 때까지 별도 보존한다. Entity 삭제와 GPU 메모리 즉시 해제를 같은 동작으로 취급하지 않는다.

## 2. 좌표, 행렬, 시간과 단위

| 항목 | 계약 |
| --- | --- |
| 월드 축 | +X 전방, +Y 오른쪽, +Z 위, LH |
| 뷰 축 | +X 오른쪽, +Y 위, +Z 전방 |
| 위치·거리 | meter |
| 선속도·가속도 | m/s, m/s² |
| 각도·각속도 | radian, rad/s. UI degree는 표시 단계에서 변환 |
| 시간 | gameplay/physics fixed tick 60 Hz; duration은 정수 tick |
| 행렬 연산 | row vector `v * M` |
| 메모리 저장 | row-major. 행벡터 연산과 별개의 계약 |
| HLSL | `row_major` 행렬, `mul(v, M)` |
| quaternion | `[x,y,z,w]`, finite·단위 길이 검사 |
| 중력 | `[0,0,-9.81]` m/s² |
| 원근 투영 초기값 | vertical FOV 60°, near 0.1 m, far 200 m |
| 깊이 초기값 | D32_FLOAT, forward Z, NDC [0,1], clear 1, LESS_EQUAL |

행렬 순서는 `local=S*R*T`, `world(child)=local(child)*world(parent)`, `clip=position*world*view*projection`이다. CPU 계산과 shader 상수 업로드에서 임의 전치를 추가하지 않는다. DirectXMath는 row vector/row-major를 사용하지만 현대 Direct3D가 LH만 요구하는 것은 아니다. [S-R1]

CharacterMotor와 물리 Collider가 있는 prototype entity 및 그 조상은 physical scale `[1,1,1]`을 요구한다. 크기는 Collider 치수로 지정한다. 시각 mesh의 local import transform은 별도이며 물리 크기를 자동 변경하지 않는다. 0 scale, non-finite 값, 물리 entity의 비균일·음수 scale은 `E_PHYSICS_UNSUPPORTED_SCALE`로 거부한다.

static render mesh는 음수 scale을 허용할 수 있다. 이때 transform determinant의 부호에 맞는 cull parity를 적용한다. static collision을 함께 만들려면 반사를 cook한 vertex와 올바른 triangle 순서에 bake하고 Jolt body transform에는 unit scale을 전달한다.

## 3. glTF·Jolt와 마하 사이의 변환

glTF와 Jolt의 기본은 RH·Y-up이고 길이는 meter를 사용한다. 마하와의 변환은 importer와 physics adapter에서만 수행한다. [S-R2, S-R3]

### 3.1 위치와 행렬

외부 column 표기 위치 `g=(x,y,z)`와 마하 column 표기 위치 `m`의 관계:

```text
m = (g.z, -g.x, g.y)
g = (-m.y, m.z, m.x)
B rows = (0,0,1), (-1,0,0), (0,1,0)
det(B) = -1
M_maha_column = B4 * M_external_column * inverse(B4)
M_maha_row = transpose(M_maha_column)
```

위치·선속도·힘은 polar vector로 B를 적용한다. 각속도·토크는 axial vector이므로 `det(B)*B`를 적용한다. 회전은 rotation matrix에 위 similarity transform을 적용하고 quaternion으로 재추출한다. quaternion xyz를 위치처럼 치환하지 않는다.

node transform, joint transform, inverse-bind matrix는 동일한 변환을 거친다. 외부 column-major float 배열을 마하 row-major로 복사할 때 storage 변환과 basis 변환을 한 곳에서 처리한다.

### 3.2 normal, tangent와 winding

- normal은 전체 변환의 inverse-transpose를 사용한다. 고정 orthogonal B만 변환할 때는 B와 같지만 개별 model scale까지 같은 방식으로 처리하지 않는다.
- canonical triangle은 `cross(v1-v0,v2-v0)`가 outward normal 방향과 일치한다.
- glTF geometry를 B로 bake할 때 triangle 인덱스 1·2를 교환한다. tangent.xyz는 B, tangent.w는 부호 반전한다.
- 기본 rasterizer는 Back cull, `FrontCounterClockwise=false`다. 음수 determinant 인스턴스의 parity를 추가로 적용한다. importer가 이미 bake한 반사를 renderer에서 다시 반전하지 않는다. Direct3D의 해당 옵션은 render target에서의 winding을 기준으로 한다. [S-R4]
- UV는 handedness 변환 때문에 자동 V-flip하지 않는다. UV 방향은 이미지 decode·sample 계약과 fixture로 확인한다.
- 기하·normal·tangent·inverse bind 중 일부만 변환한 자산을 허용하지 않는다.

### 3.3 필수 변환 fixture

`FIX-COORD-01`: glTF 삼각형 `(-1,-1,0),(1,-1,0),(0,1,0)`, normal `(0,0,1)`을 사용한다. 마하 vertex는 `(0,1,-1),(0,-1,-1),(0,0,1)`, normal은 `(1,0,0)`이다. 마하 index 0,2,1의 cross normal은 +X다. 카메라 `(5,0,0)`에서 원점을 볼 때 정면이 보이고 반대편에서는 back cull되어야 한다.

`FIX-COORD-02`: B 왕복, 부모 90도 회전·자식 이동, 단위축, CPU world/view/projection과 GPU 결과를 확인한다. float 비교 tolerance는 각 fixture에 명시하며 전체 값의 비트 일치를 요구하지 않는다.

`FIX-COORD-03`: 비대칭 글자·UV 화살표·normal-map 구를 사용해 좌우 반전, V 반전, tangent 부호 오류를 찾는다. static mesh의 mirrored instance와 원본을 함께 검사한다.

## 4. 발 위치, Collider와 CharacterMotor

### 4.1 발 위치 계약

Entity `Transform.position`은 **발바닥의 중심**이다. 바닥 z=0에서 서 있는 캐릭터의 position.z는 0이다. 카메라 목표와 gameplay 거리 계산도 이 위치를 기본으로 한다.

| 필드·파생값 | 초기 계약 |
| --- | --- |
| Collider.shape | `capsule` |
| Collider.radius | 0.35 m |
| Collider.total_height | 1.8 m, 두 반구 포함 |
| Collider.local_offset | `[0,0,0.9]` m |
| cylinder half height | `(1.8-2*0.35)/2=0.55` m |
| max slope | 45°를 radian으로 변환해 내부 사용 |
| step height | 0.3 m |
| physical scale | `[1,1,1]` |

CharacterMotor는 같은 Entity의 Collider를 참조하며 shape 치수를 중복 소유하지 않는다. Jolt의 centered capsule은 `CapsuleShape(0.55,0.35)` 형태로 구성한다. Jolt 문서의 half height는 전체 높이 절반이 아니라 **원통 부분의 절반 높이**다. [S-R5]

```text
capsule_center_maha = entity_foot + (0,0,0.9)
character_position_jolt = ToJoltPosition(capsule_center_maha)
entity_foot_after_step = ToMahaPosition(character_position_jolt) - (0,0,0.9)
```

이 경로에서는 Jolt shape 자체에 추가 0.9 m offset을 넣지 않는다. offset을 shape와 entity 양쪽에 넣으면 두 번 적용된다. 표시 mesh pivot이 발에 있지 않으면 import metadata의 visual offset으로 보정하며 physics offset과 분리한다.

### 4.2 virtual character와 query 등록

CharacterVirtual은 별도 character update가 필요한 객체이며 일반 body처럼 자동으로 공격 query에 등록된다고 가정하지 않는다. [S-R6]

prototype 계약은 다음과 같다.

- 이동은 CharacterVirtual이 처리한다.
- 같은 owner Entity를 가진 **Character layer의 kinematic sensor query proxy**를 별도로 등록한다. Collider shape와 center를 재사용한다.
- Character Collider의 authored `is_trigger=false`는 motor가 환경에 blocking하는 캐릭터라는 의미다. 별도 query proxy의 Jolt `IsSensor`는 항상 true로 설정하며 authored flag를 그대로 복사하지 않는다. motor blocking과 proxy의 rigid-body response를 분리한다.
- prototype에서 CharacterVirtual inner body는 생성하지 않는다. 별도 proxy와 inner body를 동시에 만들어 판정을 중복시키지 않는다.
- motor step 완료 후 query proxy를 실제 capsule 중심으로 동기화한다. 공격과 카메라 query는 그 뒤에 실행한다.
- CharacterVirtual 간 blocking은 전용 CharacterVsCharacterCollision 등록으로 처리한다. proxy끼리 별도의 rigid-body collision response를 추가하지 않는다.
- 여러 피격 영역은 CharacterMotor 객체 아래의 **자식 Entity별 Hurtbox Collider**로 표현한다. 각 Hurtbox의 가장 가까운 CharacterMotor 조상이 damage owner이며, 그런 조상이 없으면 의미 검사를 실패시킨다. 별도의 owner 참조 필드나 Entity당 여러 Collider를 임의로 추가하지 않는다.
- motor step 완료 후 자식 계층의 world transform과 Hurtbox shape를 함께 동기화한다. 이후 query는 Hurtbox 자식 UUID가 아니라 damage owner를 반환하며, 내부 shape ID는 진단 정보로만 보존한다.
- Entity 파괴 시 virtual character, proxy, 별도 hurtbox 등록을 함께 해제한다. stale generation은 오류다.

## 5. Collision layer와 query

layer 이름은 `WorldStatic`, `WorldDynamic`, `Character`, `Hurtbox`, `Trigger`다. `Character`는 위 query proxy이며 `Hurtbox`와 `Trigger`도 sensor/query 용도다. Camera는 body layer가 아니라 query 목적이다.

### 5.1 rigid-body response

| 조합 | 물리 반응 |
| --- | --- |
| WorldStatic ↔ WorldDynamic | blocking |
| WorldDynamic ↔ WorldDynamic | blocking |
| WorldStatic ↔ WorldStatic | 없음 |
| Character/Hurtbox/Trigger의 proxy ↔ body | rigid-body blocking 없음 |

이 표는 **body response**만 정의한다. character movement는 WorldStatic·WorldDynamic shape 및 등록된 다른 virtual character를 검사한다. virtual character가 dynamic body에 주는 상호작용은 motor adapter에서 처리하며 proxy body의 두 번째 반응으로 중복 적용하지 않는다.

### 5.2 query 목적별 기본 mask

| 목적 | 대상 layer | 추가 규칙 |
| --- | --- | --- |
| character movement·ground | WorldStatic, WorldDynamic | 자신의 body 제외, virtual character 간 검사는 별도 interface |
| attack overlap | Character, Hurtbox | 공격자 제외, damage owner 중복 제거 |
| camera obstruction | WorldStatic, WorldDynamic | 플레이어·hurtbox·trigger 제외 |
| trigger overlap | Trigger | 현재 위치 기준 진입·유지·이탈 비교 |

API의 mask 값은 실제 layer 이름 배열을 사용한다. `movement` 같은 목적별 preset은 명령·설정에서 위 배열로 해석한다. Jolt pointer·subshape id가 그대로 공개 API의 Entity를 대체하지 않는다.

Raycast/Sweep 결과는 `{entity,point,normal,distance}`로 반환하며 point·normal은 마하 world 공간, distance는 meter다. normalized direction, nonnegative distance/radius, finite 입력을 검사한다. 가장 가까운 hit를 선택하고 동률은 persistent UUID로 정렬한다.

overlap 결과는 `{entities,truncated}`이며 Character proxy와 그 자식 Hurtbox는 같은 damage owner Entity로 먼저 합친 뒤 UUID로 안정 정렬한다. 그 밖의 layer는 해당 shape의 owner Entity를 사용한다. 최대 개수는 이 중복 제거 이후의 Entity 수에 적용하며, 넘기면 `truncated=true`를 반환한다. Raycast/Sweep의 entity도 같은 owner 해석을 사용한다. 전투 검사는 잘린 결과를 정상 전체 결과처럼 사용하지 않고 실패 진단 또는 더 큰 한도로 재검사한다.

## 6. 대시와 고속 이동의 공통 수치

대시 규칙은 Luau가 소유하고 native motor는 이동·충돌을 수행한다.

| 항목 | 값 |
| --- | --- |
| fixed tick | 60 Hz |
| dash speed | 20 m/s |
| active duration | 12 ticks, 0.2초 |
| 장애물이 없을 때 의도 이동량 | 4 m |
| cooldown | 시작 tick부터 42 ticks, 0.7초 |
| invulnerability | 시작 tick부터 6 ticks, 0.1초 |

tick k에서 수락한 대시는 `[k,k+12)`에 활성, 무적은 `[k,k+6)`이다. 다음 대시의 earliest accepted tick은 `k+42`다. 예를 들어 k=100이면 active 100–111, 무적 100–105, 다음 수락 가능 tick 142다. 이 구간 정의로 시작·종료 tick의 중복 실행을 방지한다.

대시 입력을 누를 때의 수평 방향을 정규화해 유지한다. 입력 길이가 0이면 캐릭터의 마지막 유효 수평 facing을 사용한다. 방향이 잘못되거나 non-finite면 거부한다. 4 m는 외부 이동과 충돌이 없는 평지에서의 의도값이며 벽을 관통해서 맞추는 이동량이 아니다.

`set_desired_velocity`로 의도를 전달하고 capsule sweep/character update로 접촉을 해결한다. 최종 위치만 4 m 더하는 teleport로 구현하지 않는다. 막히더라도 수락된 cooldown을 취소하지 않는다. 물리에서 실제 이동량을 반환해 관통·조작감 검증에 사용한다.

`FIX-PHYS-01`: 평지에서는 수평 이동 4 m±0.02 m, 0.1 m 두께 벽에서는 capsule이 반대편으로 통과하지 않음. 0.2 m 계단은 오르고 0.4 m 계단은 막히며, 30° 경사는 지지 상태, 60° 경사는 정상 보행 지지 상태로 처리하지 않음. 허용 오차와 test scene geometry는 고정한다.

`FIX-PHYS-02`: 30/60/144 rendering FPS 조건에서 fixed tick의 대시 종료·무적 종료·재사용 시점이 동일해야 한다. 렌더링 FPS 자체를 물리 delta에 넣지 않는다. 동일 빌드·같은 설정의 재현을 검사하며 크로스머신 비트 동일 결정성을 주장하지 않는다.

## 7. DX12 device와 frame 계약

초기 renderer는 direct graphics queue 하나와 명시적 barrier를 사용한다. swapchain은 FLIP_DISCARD, buffer 2개, FrameContext 2개, sample count 1, R8G8B8A8_UNORM SDR 출력으로 시작한다. RHI는 자체 코드이며 외부 렌더링 프레임워크를 제품 기반으로 사용하지 않는다.

### 7.1 필수 기록 구조

| 구조 | 필수 필드·책임 |
| --- | --- |
| FrameContext | command allocator, upload arena, transient descriptor 범위, submitted fence |
| GpuResourceRecord | resource, 현재 known state, lastUseFence, descriptor, debug name |
| DeferredReleaseQueue | fence와 해제할 resource·descriptor·allocation |
| ShaderKey | source/include hash, entry, target, defines, DXC version |
| PsoKey | shader key, root signature, vertex layout, target formats, raster/depth/blend |

프레임 처리 순서:

1. 재사용할 FrameContext의 fence 완료를 확인한다.
2. 완료 후에만 allocator·upload·transient descriptor 범위를 reset한다.
3. immutable RenderSnapshot을 받아 upload와 resource transition을 기록한다.
4. pass별 render target·depth·shader resource 상태를 맞추고 draw한다.
5. backbuffer를 PRESENT로 바꿔 제출·Present·Signal한다.
6. 제출에서 사용한 자원에 fence value를 기록하고, 완료 fence 이하인 retire 항목만 해제한다.

fence는 CPU에서 GPU 사용 완료를 확인하는 수명 계약이며 resource barrier는 GPU 접근 상태·순서 계약이다. 서로 대체하지 않는다. [S-R7, S-R8]

RTV/DSV CPU descriptor heap과 shader-visible CBV/SRV/UAV heap을 구분한다. GPU가 읽는 descriptor를 덮어쓰지 않는다. heap 용량 초과는 `E_RENDER_DESCRIPTOR_CAPACITY`로 반환하거나 검사된 새 heap 전환을 수행한다. index silent wrap은 금지한다. [S-R9]

### 7.2 resize와 오류

WM_SIZE의 새 크기는 요청으로 기록하고 렌더 경계에서 처리한다. GPU 완료 확인 → 기존 backbuffer·관련 참조 정리 → ResizeBuffers → RTV/depth/HDR target/viewport 재생성 순서를 따른다. DXGI는 backbuffer 참조가 남은 resize를 허용하지 않는다. [S-R10]

client 크기가 0인 최소화 상태에서는 렌더와 resize를 보류한다. 메시지 처리·종료·복원은 동작해야 한다. device removed는 원인과 마지막 제출 정보를 기록해 Player를 종료하며 AgentHost는 살아 있어야 한다. 초기 버전은 장치 손실의 무중단 복원을 약속하지 않는다.

셰이더 컴파일·reflection·PSO 생성이 실패하면 기존 정상 shader/PSO를 유지한다. 새 PSO 적용 후에도 이전 PSO는 해당 fence 완료 후 해제한다. C++ 구조와 shader cbuffer layout이 다르면 런타임 draw 전에 `E_RENDER_SHADER_LAYOUT`으로 거부한다.

## 8. AssetId와 import/cook cache

AssetId는 persistent UUID이고 파일 경로·배열 인덱스와 무관하다. rename이나 재import에서 ID를 유지한다. 원본은 보존하고 cook 결과는 재생성 가능한 artifact로 관리한다.

각 asset registry 항목은 다음 의미를 가진다.

| 필드 | 의미 |
| --- | --- |
| asset_id | persistent UUID |
| kind | mesh, material, texture, skeleton, animation 등 지원 enum |
| source_uri | 프로젝트 안에서 정규화한 원본 상대 경로 |
| source_digest | 원본과 외부 buffer/image 의존성을 포함한 digest |
| settings_digest | importer 설정의 canonical digest |
| importer_version | importer 구현 버전 |
| dependency_ids | 참조 asset ID 목록 |
| target_profile | Windows x64 등 대상 profile |
| cooked_digest | 생성 artifact 내용 digest |
| status | pending, ready, failed 중 명시 상태 |

cache key에는 원본·설정·importer·의존 artifact·target profile을 포함한다. candidate cook → 검증 → artifact 보존 → active manifest 교체로 publish한다. 재import 실패 시 기존 ready artifact를 유지하며 실패 진단은 별도로 기록한다. 실패한 candidate의 일부 파일을 active 상태로 사용하지 않는다.

glTF 외부 URI는 프로젝트의 지정 자산 경로 안에서 해결한다. 파일 누락·경로 이탈·dependency cycle·AssetId 충돌은 명시 오류다. `extensionsRequired`의 미지원 항목은 로드를 거부한다. optional extension도 무시 여부와 영향이 진단에 남아야 한다. cgltf는 parser이며 renderer 기능 지원을 자동 제공하지 않는다. [S-R2, S-R11]

## 9. 단계별 glTF 지원 범위

| 범위 | 1단계 | 2단계 | 3단계 이후 |
| --- | --- | --- | --- |
| GLB/glTF | 검증된 static TRIANGLES | 동일 + skin/clip | 추가 capability 등록 |
| vertex | POSITION, NORMAL, 텍스처 사용 시 TEXCOORD_0 | JOINTS_0, WEIGHTS_0 추가 | tangent 생성·추가 속성 |
| index | u8/u16/u32를 내부 index로 정규화, unindexed triangles는 생성 | 동일 | triangle strip/fan 등 별도 지원 |
| texture | PNG/JPEG, base color | 동일 | normal, metallic-roughness, emissive, mip/cook |
| material | OPAQUE 기본 표현 | 동일 | MASK/BLEND, PBR·toon, extension별 지원 |
| animation | 없음 | TRS LINEAR/STEP, skeleton당 128 joints 이하 | resampling, CUBICSPLINE 등 등록된 범위 |
| skin weights | 없음 | vertex당 JOINTS_0/WEIGHTS_0의 4개 이하 | 추가 세트 지원 또는 명시 변환 |
| sparse accessor·morph | 미지원 오류 | 미지원 오류 | 별도 capability와 fixture |

각 지원 여부는 capabilities에서 조회된다. 자산에 사용된 기능이 현재 단계의 지원 범위를 벗어나면 오류나 명시한 단순화 정책을 반환한다. 원본을 조용히 변형하거나 잘못 그린 뒤 성공 처리하지 않는다. 미지원 PBR 부가 texture가 있는 자산을 기본 재질로 미리 보는 경우에는 `preview_degraded=true`와 누락 feature 목록을 반환하며 출시 cook 성공으로 취급하지 않는다.

skinning 입력 검증:

- joint index는 skin.joints 배열 범위 안에 있어야 한다.
- weight는 finite·nonnegative여야 한다. 합이 0이면 거부한다.
- weight 합 S가 양수이고 `abs(S-1)≤0.01`이면 importer가 normalize하고 변경량을 기록한다. 그보다 큰 편차는 기본 정책에서 `E_ASSET_INVALID_WEIGHT`다. 별도 수리 옵션을 도입하면 설정·전후 값·새 cook key를 남긴다. 4개를 초과한 영향이나 추가 WEIGHTS 세트를 조용히 버리지 않는다.
- inverse-bind 행렬과 joint 순서는 일치해야 한다. inverse bind가 없는 glTF는 규격의 identity 의미를 적용한다.
- skeleton hierarchy의 cycle·존재하지 않는 parent·clip 대상 누락·NaN TRS·0 quaternion을 거부한다.
- prototype skinned character는 positive unit physical scale과 검증된 skeleton을 사용한다. static mirrored mesh 처리와 skin 회전·scale 지원을 혼동하지 않는다.

## 10. Animation palette와 in-place 이동

CPU Animation 모듈은 clip의 local TRS를 평가하고 parent-first 순서로 global pose를 계산한다. quaternion blend는 단위 길이를 유지하며 loop 경계와 STEP을 구분한다. GPU는 동일 pose의 palette를 읽어 vertex skinning을 수행한다.

이 구현은 **asset-space/world-space palette 경로**를 기본으로 한다. row vector 기준:

```text
palette[j] = inverseBind[j] * jointGlobalInAsset[j]
p_asset = sum(weight[j] * (p_mesh * palette[j]))
p_world = p_asset * engineAssetInstanceWorld
```

glTF mesh node transform을 결과에 다시 곱해 중복 적용하지 않는다. mesh-local palette를 선택하는 대안은 inverse mesh transform과 후속 mesh transform이 쌍으로 상쇄돼야 하며 이 경로와 혼용하지 않는다. joint 순서와 inverse bind는 같은 인덱스를 사용한다. [S-R2]

prototype의 이동·회전 주도권은 CharacterMotor와 Luau 규칙에 있다. clip은 in-place로 사용한다. root-motion displacement를 시각 mesh에만 추가해 capsule에서 벗어나게 만들지 않는다. root motion은 추출 → collision 적용 → 실제 이동량 반영이라는 별도 계약을 만든 뒤 도입한다.

공격 active window와 무적·cooldown 시계는 fixed tick을 사용한다. animation frame rate나 렌더 frame 수가 피해 판정을 결정하지 않는다. 피격·공격 clip 시작은 gameplay event의 결과로 전달한다.

`FIX-SKIN-01`: bind pose의 vertex가 원본 기준 위치와 일치하고 CPU reference와 GPU 결과 오차가 1e-4 m 이하인지 확인한다. fixture의 scale과 좌표 범위를 작게 고정한다. 한 관절 90도 회전, 두 관절 가중치, 비대칭 무기 부착, loop 경계도 검사한다.

## 11. 재질 필드와 색 공간

아래는 마하 재질의 의미 계약이다. 실제 JSON Schema는 공통 asset schema가 생성·검증하되 같은 이름·범위를 사용한다. unknown field와 non-finite 값은 거부한다.

| 필드 | 타입·단위·범위 | 의미 |
| --- | --- | --- |
| schema_version | integer, 1 | 재질 데이터 규격 |
| asset_id | UUID string | 재질 ID |
| model | unlit / pbr / toon | shading model |
| base_color_linear | number[4], [0,1] | linear RGB와 alpha factor |
| base_color_texture | AssetId 또는 null | RGB sRGB 입력, alpha linear |
| metallic | number, [0,1] | 금속성 |
| roughness | number, [0,1] | 거칠기. 계산 안정화 epsilon은 shader 내부 정책 |
| metallic_roughness_texture | AssetId 또는 null | linear G=roughness, B=metallic |
| normal_texture | AssetId 또는 null | linear tangent-space normal |
| normal_scale | finite number, [0,4] | normal-map XY 조절의 prototype 범위 |
| emissive_linear | number[3], 각 값≥0 | linear 발광 색·강도 |
| emissive_texture | AssetId 또는 null | RGB sRGB 입력 |
| alpha_mode | opaque / mask / blend | 현재 단계 capability와 함께 검사 |
| alpha_cutoff | number, [0,1] | mask 기준. 기본값 0.5 |
| double_sided | boolean | 양면 raster와 normal 처리 |
| casts_shadow / receives_shadow | boolean | 그림자 참여·수신 |
| toon | object 또는 미존재 | model=toon일 때만 요구 |

toon 객체는 `bands` integer 2–8, `thresholds` strictly increasing number[1..7]이며 길이는 bands-1, 값은 (0,1)이다. `shadow_color_linear`는 RGB [0,1], `outline_width_px`는 [0,8] pixel, `outline_color_linear`는 RGBA [0,1]이다. threshold·width·색은 같은 이름으로 CLI·편집기·AI에 노출한다.

일반 마하 신규 PBR 재질 기본값은 metallic=0, roughness=0.5로 제안한다. **glTF import에서는 이 기본값으로 덮어쓰지 않고 glTF 값·기본값을 보존한다.** baseColor/emissive의 sRGB decode와 metallic/roughness/normal의 linear sample을 구분한다. glTF는 metallic-roughness G/B 채널과 base color alpha의 의미를 정의한다. [S-R2]

색 처리 규칙:

1. sRGB texture는 sample 전에 올바르게 decode하고 linear에서 조명·blend한다.
2. HDR scene color는 RGBA16F를 사용한다.
3. exposure와 tonemap으로 linear SDR 색을 만든다.
4. HUD 색도 linear SDR로 변환해 합성한다.
5. 마지막 output pass에서 sRGB로 한 번 인코딩하고 UNORM swapchain에 기록한다. output shader encode와 sRGB RTV 자동 encode를 동시에 사용하지 않는다.

## 12. PBR·툰 pass와 관측

4단계 기본 pass:

`DirectionalShadow → Opaque/SkinnedForward → AlphaMask/지원 Transparent → Outline → Exposure/Tonemap → LinearHUD → OutputSRGB → Present`

PBR와 툰은 scene visibility, mesh, skinning, camera, shadow input, GPU lifetime과 asset ID를 공유한다. shading model과 재질 파라미터를 분리한다. PBR는 metallic-roughness와 명시한 BRDF를 사용하고, 툰은 ramp·shadow tint·specular shape·선택 outline을 사용한다.

직사광 PBR 확인 뒤 IBL·prefilter·BRDF LUT를 별도 작업으로 추가한다. 초기 shadow는 directional 한 개와 PCF다. cascade, TAA, SSR, GPU occlusion, mesh shader, DXR은 대표 게임의 측정 근거와 추가 fixture가 생긴 뒤 도입한다.

`FIX-COLOR-01`: 조명 없는 0.18 linear 회색과 대응 sRGB 출력, baseColor와 데이터 texture의 동일 입력을 비교해 중복 gamma와 잘못된 decode를 찾는다.

`FIX-MATERIAL-01`: metalness 0/1·roughness 0/0.5/1 구, normal-map 축 방향, MASK 알파 경계, 양면 재질의 뒷면 normal을 확인한다. 미지원 BLEND는 오류로 남는다.

`FIX-STYLE-01`: 같은 camera·시간·노출·전투를 PBR/툰으로 실행한다. 정지 screenshot뿐 아니라 이동 중 shadow·outline shimmer, 작은 캐릭터와 공격 범위 가독성을 확인한다. ‘언리얼/젤다와 동일’은 완료 기준이 아니다.

## 13. 오류 코드와 진단

오류는 공통 Diagnostic envelope의 `code/subsystem/message`에 넣고 가능한 `asset_id`, `file`, `line`, `entity_id`, `tick`, 원인 값·허용 범위를 추가한다. user-facing 문장은 한국어로 제공할 수 있지만 code는 안정적으로 유지한다.

| code | 거부·중단 조건 |
| --- | --- |
| E_RENDER_DEVICE_UNSUPPORTED | 필요한 DX12 기능·format·shader profile 미지원 |
| E_RENDER_DEVICE_REMOVED | 장치 제거·reset. Player 종료와 원인 기록 |
| E_RENDER_DESCRIPTOR_CAPACITY | 안전하게 할당할 descriptor 공간 없음 |
| E_RENDER_SHADER_COMPILE | shader compile 실패 |
| E_RENDER_SHADER_LAYOUT | C++/shader 데이터 layout·root signature 불일치 |
| E_ASSET_SOURCE_MISSING | 원본·buffer·image 누락 |
| E_ASSET_URI_OUTSIDE_PROJECT | 승인한 자산 root 밖의 URI |
| E_ASSET_UNSUPPORTED_REQUIRED_EXTENSION | extensionsRequired의 미지원 기능 |
| E_ASSET_UNSUPPORTED_FEATURE | topology·sparse·morph·clip interpolation 등 미지원 |
| E_ASSET_INVALID_JOINT | 범위 밖 joint index·잘못된 skeleton 참조 |
| E_ASSET_INVALID_WEIGHT | 음수·non-finite·합0 weight 또는 지원 수 초과 |
| E_ASSET_INVALID_TRANSFORM | NaN/Inf·0 quaternion·유효하지 않은 행렬 |
| E_ASSET_REFERENCE | 누락·중복 AssetId 또는 잘못된 dependency |
| E_MATERIAL_SCHEMA | 재질 field·범위·조건 위반 |
| E_PHYSICS_UNSUPPORTED_SCALE | prototype 물리 객체·부모의 비단위 scale |
| E_PHYSICS_INVALID_SHAPE | radius≤0 또는 total_height<2*radius 등 |
| E_PHYSICS_QUERY_TRUNCATED | 완전한 결과가 필요한 검사에서 query 잘림 |

지원 범위 밖 기능을 비활성화한 미리 보기는 warning과 `preview_degraded=true`로 표시한다. 완전한 import/cook 성공과 혼동하지 않는다.

## 14. 도구체인과 수용 증거

`doctor`는 compiler full version, Windows SDK, CMake, DXC hash/version, Jolt/cgltf/Luau revision, GPU adapter·driver·capability를 기록한다. MSVC 14.52 릴리스 문서는 production `/std:c++23`를 제공한다고 명시한다. 예전 개별 `/std` 문서의 preview-only 설명과 혼동하지 않는다. 실제 설치 compiler에서 feature smoke compile을 수행한 뒤 lock한다. [S-R12]

수용 검사는 다음 증거를 보존한다.

- `FIX-*`별 입력 자산·scene hash, 실행 build, 성공 조건, 실제 결과.
- correctness run의 DX12 debug ERROR/CORRUPTION 0, finite transform, lifecycle counter.
- rendering FPS와 분리한 fixed tick combat 결과.
- 1,000 frames 및 resize/minimize/restore 반복 시 crash·invalid access 없음.
- 대표 전투 30분 반복에서 crash 0과 warming 이후 RAM/VRAM trend.
- performance run은 GPU validation을 끄고 scene·resolution·camera path·GPU/driver·vsync를 고정한다. CPU/GPU frame median/p95/p99, pass time, asset count와 peak memory를 기록한다.
- 목표 1080p/60 Hz는 측정 전에는 목표로만 표시한다. CPU·GPU 시간이 겹칠 수 있으므로 단순 합계로 frame time을 계산하지 않는다.
- clean Windows package는 원본 shader 즉석 compile·원본 asset import·개발 API key를 요구하지 않는다. 재빌드를 위한 원본·도구 lock은 별도 보존한다.

## 15. 공식 출처

공식 자료는 기술 사실의 근거이며, 마하엔진의 선택·수치·구현 완료를 증명하지 않는다.

- **S-R1. DirectXMath convention:** https://learn.microsoft.com/en-us/windows/win32/dxmath/pg-xnamath-getting-started
- **S-R2. glTF 2.0 specification:** https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html
- **S-R3. Jolt conventions and character overview:** https://jrouwe.github.io/JoltPhysicsDocs/5.3.0/ (설계 확인용 문서 버전이며 최신 버전 주장 아님)
- **S-R4. D3D12 rasterizer winding:** https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc
- **S-R5. CapsuleShape half-height:** https://jrouwe.github.io/JoltPhysicsDocs/5.3.0/class_capsule_shape.html
- **S-R6. CharacterVirtual:** https://jrouwe.github.io/JoltPhysicsDocs/5.3.0/class_character_virtual.html
- **S-R7. GPU fence lifetime:** https://learn.microsoft.com/en-us/windows/win32/direct3d12/fence-based-resource-management
- **S-R8. Resource barriers:** https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12
- **S-R9. Descriptor heaps:** https://learn.microsoft.com/en-us/windows/win32/direct3d12/descriptor-heaps
- **S-R10. ResizeBuffers:** https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-resizebuffers
- **S-R11. cgltf:** https://github.com/jkuhlmann/cgltf
- **S-R12. MSVC 14.52 release:** https://learn.microsoft.com/en-us/cpp/overview/what-s-new-for-msvc?view=msvc-180
