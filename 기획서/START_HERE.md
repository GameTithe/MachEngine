# 마하엔진 8단계 구현 문서 묶음

기준: 마하엔진 구현 실행계획 v1.0 / 분할일: 2026년 12월 9일

기존 **0–7단계, 총 8단계**를 문서 **01–08**로 나눴다. 새 단계 체계를 만든 것이 아니며 본문과 작업 ID는 원문 그대로다. 원문 PDF의 쪽 번호를 유지했다. 예를 들어 문서 01의 첫 장은 원문 20쪽이며, 누락이 아니다.

## 8개 단계 문서

| 문서 번호 | 기존 단계 | 문서 | 원문 쪽 | 작업 / 검사 |
| --- | --- | --- | --- | --- |
| 01 | 0단계 | [개발 작업실](01_Development_Workspace/Maha_01_Stage0_Development_Workspace.pdf) | 20–22 | 7 / 7 |
| 02 | 1단계 | [첫 장면과 자체 렌더러](02_First_Renderer_and_Run/Maha_02_Stage1_First_Renderer_and_Run.pdf) | 23–27 | 8 / 7 |
| 03 | 2단계 | [탑다운·3인칭 액션 프로토타입](03_Action_Prototype/Maha_03_Stage2_Action_Prototype.pdf) | 28–30 | 10 / 12 |
| 04 | 3단계 | [반복 제작 환경](04_Editor_and_Assets/Maha_04_Stage3_Editor_and_Assets.pdf) | 31–33 | 7 / 4 |
| 05 | 4단계 | [PBR·툰 렌더링](05_PBR_and_Toon/Maha_05_Stage4_PBR_and_Toon.pdf) | 34–37 | 6 / 2 |
| 06 | 5단계 | [완성 게임과 출시 후보](06_Complete_Game/Maha_06_Stage5_Complete_Game.pdf) | 38–41 | 7 / 4 |
| 07 | 6단계 | [Steam 출시](07_Steam_Release/Maha_07_Stage6_Steam_Release.pdf) | 42–44 | 6 / 3 |
| 08 | 7단계 | [출시 후 운영과 확장](08_Post_Release/Maha_08_Stage7_Post_Release.pdf) | 45–45 | 4 / 1 |

## 처음 시작할 때

1. [공통 설계·구현 계약·전문 용어·출처](00_Common/Maha_Common_Architecture_and_Contracts.pdf)를 확인한다. 원문 1–19쪽과 46–56쪽을 모았다.
2. 문서 01(기존 0단계)의 개발 작업실부터 구현을 시작한다. 각 단계의 PDF는 읽기용, 같은 이름의 Markdown은 AI 전달·편집용이다.
3. 각 폴더의 TASKS.json과 TEST_CASES.json으로 해당 단계의 작업과 수용 검사를 확인한다. 전체 작업 의존성의 기준은 [원본 BACKLOG.json](00_Common/Implementation_Kit/BACKLOG.json)이다.
4. API·스키마·예제·fixture·검증 스크립트는 [공통 구현 키트](00_Common/Implementation_Kit/START_HERE.md)를 사용한다. 원본 키트 파일은 바이트 그대로 보존했다.

## 단계 사이의 선행 조건

문서 번호는 읽는 순서다. 모든 작업을 한 줄로 직렬 실행해야 한다는 뜻은 아니다. 기존 depends_on을 유지했다.

- 문서 06의 게임 범위 정의(S5-01)는 S3-07 후 시작할 수 있어 문서 05의 화풍 작업과 병행할 수 있다. 실제 패키징(S5-05)은 S4-06을 포함한 선행 작업이 필요하다.
- 문서 07의 Steam 준비(S6-01)는 S2-10 후부터 병행한다. beta 업로드(S6-03)는 S5-07 출시 후보 동결 후 진행한다.
- 문서 08의 출시 버전 보존(S7-01)은 S5-07 후 시작한다. 실제 업데이트(S7-02)는 S6-06 공개 확인과 S7-01이 모두 필요하다.

각 TASKS.json의 cross_stage_dependencies는 다른 단계 작업을 가리킨다. 부분집합 파일만으로 모든 선행 조건이 충족되는 것은 아니다. TEST_CASES.json은 공통 fixture를 상대 경로로 참조하므로 폴더 구조를 유지한다.

## 범위와 상태

- 문서 01–03(기존 0–2단계)이 첫 플레이 가능한 프로토타입의 구현 범위다.
- 문서 04–08은 반복 제작, 화풍 확정, 게임 완성, Steam 출시, 출시 후 운영까지 다룬다.
- 문서 08은 원문 자체가 1쪽이며 분할 과정의 누락이 아니다.
- 전체는 55개 작업과 40개 수용 검사 시나리오다. 이 수치는 구현 계획의 항목 수이며 실제 엔진·GPU·API·Steam 검사를 실행했다는 의미가 아니다.
- 공통 30쪽과 단계 문서 26쪽을 합하면 원문 56쪽 전체다. PDF 분할본의 모든 페이지는 원문과 텍스트·화면 출력이 동일한지 확인했다.

## 구현 AI에게 전달할 문장

> START_HERE.md와 00_Common의 공통 설계·계약을 먼저 읽어라. 현재 구현할 단계 폴더의 Markdown, TASKS.json, TEST_CASES.json을 확인하고 원본 BACKLOG.json의 depends_on을 지켜라. 구현 완료나 검사 통과는 실제 증거가 있을 때만 기록하라. 첫 구현은 문서 01의 S0-01부터 시작하라.
