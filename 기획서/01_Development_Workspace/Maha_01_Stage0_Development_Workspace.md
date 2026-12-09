# 마하엔진 01. 개발 작업실

기존 0단계 / 구현 실행계획 v1.0 분할본 / 2026년 12월 9일

범위: 빌드 환경·C++ 코어·CLI·Luau·LLM API·작업 복구. 원문 PDF 20–22쪽. 본문은 원문 그대로 유지했다.

공통 설계·전문 용어·공식 출처는 [공통 문서](../00_Common/Maha_Common_Architecture_and_Contracts.md)를 함께 읽는다. 기존 작업 ID와 단계 간 선행 조건은 유지한다.

---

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
