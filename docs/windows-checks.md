# Windows 검사와 야간 실패 대응

## 로컬

Node 24 이상과 Visual Studio의 CMake를 사용합니다. `git fetch origin` 후 `node tools/ci/check.mjs --list`는 분기점부터의 변경, 스테이징, 작업 중인 파일, 새 파일을 합쳐 검사 범위를 표시합니다. `node tools/ci/check.mjs`는 선택된 Release 대상만 빌드합니다. 한 파일의 범위만 확인할 때는 `--file engine/modules/catalog.cpp`처럼 지정합니다. 새 CTest는 `tools/ci/plan.mjs`에 실행 파일과 야간 그룹을 등록하세요.

- `node --test tools/ci/ci.test.mjs`로 분류, 누락 방지와 오류 보고 규칙을 확인합니다.
- `node tools/ci/check.mjs --lane pr --base origin/main`은 두 커밋의 차이로 PR 검사를 재현합니다. 원격 PR에서는 GitHub가 합성한 병합 커밋과 이벤트의 기준 커밋을 비교합니다.
- `ctest --test-dir out/build/windows-build-test -C Release -R '^studio_wiki$' --output-on-failure`처럼 실패 건만 다시 실행합니다. 호환성 검사는 깨끗한 소스가 필요합니다. 사용자 변경을 지우지 말고 해당 리비전 전용 워크트리를 사용하세요.
- 전체 실행은 명시적으로 필요한 경우만 `cmake --workflow --preset windows-build-test`로 수행합니다. 기본 프리셋은 Debug이고 Actions는 Release입니다.

## GitHub Actions

[Windows checks](https://github.com/GameTithe/MachEngine/actions/workflows/windows-checks.yml)에서 PR의 핵심 CTest와 두 Agent의 타입 검사·오프라인 테스트를 확인합니다. 빌드, 렌더러, 모듈 로딩 등 변경 영역에 따라 검사가 추가됩니다. 패키지 관련 변경은 별도 Windows VM에서 동일한 독립 실행본을 확인합니다. Codex 리뷰 승인 워크플로는 해당 PR 커밋의 검사 성공을 확인한 뒤 승인합니다.

매일 04:17 KST에 기본 브랜치의 회귀 검사를 예약합니다. GitHub 대기열에 따라 시작이 늦어질 수 있습니다. 수동 실행도 가능합니다. 각 그룹은 별도 Windows VM에서 실행하며 다른 그룹의 실패 때문에 중단되지 않습니다. CTest 로그와 JUnit 파일은 7일 동안 보관합니다. Python 3.12, `tools/character/requirements.txt`와 `MAHA_CHARACTER_PYTHON`을 구성하고 테스트 등록 누락을 확인합니다. 실제 유료 모델 호출과 선택 설치하는 AetherFX SDK 검사는 제외합니다.

| 그룹 | 범위 |
| --- | --- |
| contracts | 기본 계약, 렌더링, 에디터, 에셋, 두 Agent와 CLI 오프라인 통합 |
| player, gameplay, editor | 카메라, 캐릭터, 렌더 기준, 전투, 저장과 재가져오기 |
| transitions, compatibility | 프로필 전환 및 호환성·복구 |
| gpu | studio_native, studio_parity, studio_verification, studio_jobs, studio_persistence, studio_wiki, studio_play_dx12 |

일반 Windows VM은 `MAHA_TEST_WARP=1`로 소프트웨어 DX12를 사용합니다. 이 모드는 실제 GPU 실행 증거가 되지 않습니다. 기본 65개 중 58개를 일반 VM에서 검사합니다. 실 GPU 7개는 별도 Windows GPU 러너의 레이블을 저장소 변수 `MACH_WINDOWS_GPU_RUNNER`로 지정하면 main의 야간·수동 실행에만 추가됩니다. 미지정 시 plan 요약에 7개를 미실행으로 표시합니다. 공개 PR 코드가 접근 가능한 개인 PC를 러너로 연결하지 마세요. 전용 환경에서는 VS, DX12 디버그 레이어와 데스크톱 세션이 필요합니다.

## 실패 대응

야간 main 검사만 GitHub 이슈를 기록합니다. 동일 커밋·그룹의 수정 요청은 중복 전송하지 않습니다. 실패한 SHA에 대응하는 병합 PR이 있으면 그 PR에, 없으면 이슈에 Codex 수정을 요청합니다. 설정·러너 준비 오류는 환경 점검으로 남깁니다. 원시 로그와 개인 로그인 정보를 이슈에 옮기지 않습니다.

요청 댓글만으로 착수나 수정 완료를 판정하지 않습니다. 연결된 계정의 응답, 수정 PR, 실패 검사 재통과를 각각 확인하세요. 수정은 최신 main에서 분기하고 검사를 약화하지 않습니다. 검토와 검사 후 Squash 병합합니다. 다음 야간 검사에서 정상 복구를 확인한 이슈를 닫습니다. GPU 실패 이슈는 GPU 검사 없이 닫지 않습니다.
