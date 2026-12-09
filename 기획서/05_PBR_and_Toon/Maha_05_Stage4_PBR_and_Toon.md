# 마하엔진 05. PBR·툰 렌더링

기존 4단계 / 구현 실행계획 v1.0 분할본 / 2026년 12월 9일

범위: 색 공간·재질·조명·그림자·화풍 비교·성능 측정. 원문 PDF 34–37쪽. 본문은 원문 그대로 유지했다.

공통 설계·전문 용어·공식 출처는 [공통 문서](../00_Common/Maha_Common_Architecture_and_Contracts.md)를 함께 읽는다. 기존 작업 ID와 단계 간 선행 조건은 유지한다.

---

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
