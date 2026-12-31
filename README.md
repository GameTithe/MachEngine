# MachEngine

MachEngine은 C++23과 DX12로 만든 Windows 게임 엔진입니다. 카메라·조작·조준·렌더링·전투를 모듈로 조합하고, 게임 규칙을 Luau로 실행합니다. 편집기와 Codex는 같은 엔진 명령으로 프로젝트를 읽고 변경합니다.

## MachStudio로 시작하기

Windows x64, Visual Studio C++ 데스크톱 개발 도구, CMake와 Windows SDK가 필요합니다. **MachStudio.cmd**를 실행하면 개발용 Release 편집기와 CLI를 빌드하고 DX12 편집기가 열립니다. AI 패널, MCP와 프로젝트 Wiki는 Node.js 24 이상을 사용합니다.

1. **새 프로젝트**를 만들거나 **기존 프로젝트 열기**에서 폴더를 고르세요. 새 게임은 기본적으로 Windows 문서 폴더의 `MachProjects`에 저장됩니다. `.\MachStudio.cmd -Workspace D:\Games`로 경로를 바꿀 수 있습니다. 기존 `out/projects`의 게임도 원래 위치에서 열 수 있습니다.
   - **Obsidian 연동 → 새 Wiki**를 그대로 두면 기획 양식, 시스템 노트와 개발 이력이 만들어집니다. **기존 기획서**를 선택하면 이 게임 전용 폴더를 지정하세요. 기존 문서는 **Codex와 MCP에 관련 문서 제공**을 켜야 AI가 참조합니다. [연결과 동기화](docs/project-wiki.md) · [게임 버전과 독립 Git](docs/game-projects.md)
2. **계층 구조** 또는 **장면**에서 객체를 선택하세요. **큐브 추가**로 만든 객체를 Q/W/E/R로 선택·이동·회전·크기 조절하고 **인스펙터**에서 이름과 색을 바꿀 수 있습니다. F로 선택한 객체를 화면에 맞춥니다.
   - 장면에서 마우스 오른쪽 버튼을 누른 채 마우스로 시선을 돌리고 WASD로 이동합니다. Q는 하강, E는 상승입니다. Shift를 누르면 4배로 이동하고 휠을 돌리면 기본 이동 속도가 바뀝니다.
   - Alt와 왼쪽 버튼을 누른 채 드래그하면 초점을 중심으로 회전합니다. 휠 드래그로 화면을 평행 이동하고 휠을 굴려 확대하거나 축소합니다.
3. Ctrl+Z와 Ctrl+Y로 편집을 취소하거나 다시 적용합니다. Ctrl+S로 저장하면 후보를 실제 Player에서 검증합니다. 첫 빌드는 몇 분 걸릴 수 있습니다.
4. F5로 플레이하고 F6으로 멈춘 뒤 F7로 한 틱씩 진행합니다. **게임 저장**과 **불러오기**는 진행 상태에 적용됩니다. Shift+F5로 플레이를 종료합니다.
5. 로그인한 Codex에 **AI 어시스턴트**에서 “선택된 객체와 위치를 알려 줘”라고 요청할 수 있습니다. 계정 사용량이 발생합니다. 수동 편집과 플레이에는 Codex가 필요 없습니다.
6. 하단 **AI 에셋 → 생성**에서 카테고리를 고른 뒤 프롬프트나 이미지를 입력합니다. **크게 보기**로 라이브러리와 3D 미리보기를 함께 열 수 있습니다. 검사를 통과해 등록된 모델은 **장면에 배치**하거나 도킹된 카드에서 장면 바닥으로 끌어 놓으세요. [생성 환경과 사용법](tools/character/README.md)을 먼저 확인하세요.

**AI 어시스턴트로 게임 만들기** · 플레이를 멈추고 작업을 저장한 뒤 “흰색 로봇에 청록 수정검을 만들어 장착해 줘. 공격할 때 검을 휘두르고 좌클릭하면 청록 검격, 명중하면 금빛 불꽃을 보여 줘”라고 요청하세요. 캐릭터, 무기, 동작, 효과와 Luau를 한 변경으로 저장하고 **결과 플레이**에서 확인할 수 있습니다. [설치와 제작 예시](docs/creative.md)를 먼저 확인하세요.

[C++ 게임 편집과 Windows 내보내기](docs/native-game-projects.md) · [AI 명령과 MCP 연결](tools/studio-agent/README.md) · [실행 상태 이전과 저장](apps/studio/PLAY_MODE.md) · [기존 웹 편집기](apps/editor/README.md)

### AetherFX 이펙트 제작

1. Windows x64에서 PowerShell 7.4 이상으로 `pwsh -File tools/vfx/install.ps1`을 실행합니다. [설치와 Codex MCP 연결](tools/vfx/install.md)에 필요한 도구와 재설치 방법이 있습니다. 이펙트를 쓰지 않는 프로젝트는 설치를 건너뛰어도 됩니다.
2. MachStudio에서 프로젝트를 열고 **창 → 이펙트 제작 → 이펙트 작업창 열기**를 선택합니다. **로컬 예제**에서 `lightning_strike`를 렌더하거나 연출 설명과 참고 자료를 입력해 Codex로 시안을 만듭니다. 로컬 예제에는 계정이 필요 없습니다. AI 생성에는 로그인한 ChatGPT 계정 사용량이 적용됩니다.
3. **게임에 연결**에서 **시작 · 월드 원점**과 **시작 시 반복**을 선택해 시안을 승인하고 등록합니다. **이펙트** 탭의 **목록 새로고침** 후 F5로 재생합니다. 전투 효과는 공격 시작, 명중, 사망 중 하나로 연결합니다.
4. 처음 활성화하거나 마지막 효과를 끄면 Player 빌드 구성이 바뀝니다. CLI에서는 `maha build --project <경로>`를 다시 실행하세요. 편집기에서 실행 중인 게임에는 정지 후 다시 플레이할 때 반영됩니다.

[시안 생성·비교·수정과 CLI](tools/vfx/WORKBENCH.md) · [실시간 재생과 Windows 패키지 검사](engine/vfx/README.md)

### 새 프로젝트와 설정

- **Ctrl+O**로 다른 프로젝트를 엽니다. 플레이를 정지하고 변경을 저장한 뒤 전환하세요. `.\MachStudio.cmd -Project "D:\Games\MyArena"`로 바로 열 수 있습니다. 외부 프로젝트는 원래 위치에서 편집합니다. 옮기거나 백업할 때는 숨김 폴더 `.maha`까지 포함한 전체 폴더를 복사하세요.
- **Ctrl+N**으로 새 아레나를 만듭니다. **렌더 형식**에서 툰 또는 PBR을, **카메라 형식**에서 1인칭·3인칭·탑다운 중 하나를 고릅니다.
- 기존 프로젝트는 상단 **렌더**와 **카메라** 메뉴에서 각각 바꿀 수 있습니다. 창이 좁으면 **Ctrl+,** 로 **프로젝트 설정**을 여세요. 각 항목에 마우스를 올리면 바뀔 연결을 미리 볼 수 있습니다.
- **모듈 세부 설정**에서 첫 실행에 쓸 값을 지정할 수 있습니다. 생성 후에도 **프로젝트 설정**에서 같은 항목을 바꿀 수 있습니다. 숫자는 드래그하거나 Ctrl+클릭으로 입력하고 **기본값**으로 복원합니다. 비활성 항목에 마우스를 올리면 이유가 표시됩니다.
- **카메라**에서 3인칭 거리와 1·3인칭 회전 속도를 조절합니다. **조작**에서 WASD와 방향키, 카메라 기본 조준과 이동 방향 조준을 선택하고 이동 속도를 정합니다. 다른 시점으로 바꿔도 이전에 설정한 3인칭 거리가 유지됩니다.
- **게임플레이**에서 전투, 공격력, 상호작용과 길찾기를 설정합니다. 상호작용을 켜면 Game에서 E 키로 4m 이내의 구조물 표시를 켜고 끌 수 있습니다. 탑다운에서는 대상 쪽에 커서를 두세요.
- 플레이 중 설정을 바꾸면 새 Player가 같은 틱에서 DX12 장면과 게임 상태를 복원한 뒤 실행을 이어갑니다. 새 조합은 빌드 시간이 걸릴 수 있습니다. **DX12 실행 확인**은 현재 리비전의 Player가 실제 프레임을 제출했을 때 표시됩니다.

[프로젝트 저장 구조와 모듈 등록 예제](apps/studio/PROJECT_PERSISTENCE.md) · [모듈 설정 작성법과 적용 범위](apps/studio/MODULE_SETTINGS.md)

`-ResetLayout`으로 패널 배치를 초기화하고 `-BuildOnly`로 실행 없이 빌드합니다. 웹 편집기는 `.\MachStudio.cmd -Web`으로 실행합니다. `-SoftwareDx12`와 `-NoBrowser`도 웹 편집기를 사용합니다.

## CLI와 AI로 액션 프로젝트 바꾸기

```powershell
.\MachStudio.cmd -BuildOnly
$maha = 'out/build/windows-development/Release/maha.exe'
$game = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'MachProjects/MyArenaDemo'
& $maha project inspect
& $maha project create $game --preset action.third_person.pbr --target windows-x64
& $maha project inspect --project $game
& $maha profile plan --project $game --preset action.top_down.toon --set combat.rules.damage=17 --output-plan out/action.plan.json
& $maha change apply --project $game --plan out/action.plan.json --expected-revision 0 --request-id action-01
& $maha run --project $game --headless --ticks 2 --capture out/arena.bmp
& $maha history list --project $game
```

`project inspect`는 로컬에서 해석 가능한 프리셋과 제외 사유를 돌려줍니다. 프로젝트를 지정하면 현재 바인딩, 의존성 순서, 장면, 설정 범위와 이력을 함께 읽습니다. 이동 속도는 위 계획의 `--set`에 `movement_speed=7.25`처럼 0.01~32 m/s 사이의 값을 지정합니다. `build`가 null이면 현재 리비전과 일치하는 빌드를 찾지 못한 상태입니다. 실제 프레임은 `run --capture`로 확인하세요.

```powershell
$id = [guid]::NewGuid().ToString()
& $maha scene plan --project $game --entity $id --field create --value '[1,2,0.5]' --output-plan out/cube.plan.json
& $maha change apply --project $game --plan out/cube.plan.json --request-id cube-01
& $maha history undo --project $game --output-plan out/undo.plan.json
& $maha change apply --project $game --plan out/undo.plan.json --request-id undo-01
& $maha ask '3인칭으로 바꾸고 공용 공격 피해량을 20으로 설정해 줘' --project $game --request-id ask-01
```

- `--output-plan`에 새 파일 경로를 지정하세요. 숫자의 JSON 표현까지 해시에 포함하므로 엔진이 쓴 파일을 그대로 적용합니다. 같은 요청 ID와 같은 계획을 재전송하면 기존 결과를 돌려줍니다.
- `scene plan`은 UUID 기준으로 `create`(큐브 위치), `translation`(m), `rotation`(xyzw), `scale`, `color`(RGBA), `parent`(JSON 문자열 또는 null), `delete`(true)를 지원합니다. 부모를 바꿀 때 월드 변환을 유지하며 순환, 전단 변환, 참조가 남은 삭제를 거부합니다.
- `primitive.scene.json`은 원본입니다. 편집된 장면은 프로젝트의 `scenes/<SHA-256>.scene.json`에 저장하고 적용 시 `settings.scene_snapshot`으로 선택합니다. 계획만 만든 장면도 폴더에 남습니다. 복사할 때 원본, 장면 폴더, 에셋과 `.maha` 저널을 함께 보존하세요. 원본을 외부에서 바꾸면 기존 스냅샷과 충돌하므로 원래 바이트를 복원해야 합니다.
- `history undo`와 `history redo`는 복구 계획을 만듭니다. 적용하면 새 리비전이 생깁니다. 기존 저널은 현재 상태에서 이력이 시작되고, 외부에서 직접 고친 프로젝트나 장면은 새 기준점이 됩니다. 실행 중 체력·위치는 새 Player에서 초기화됩니다.
- 액션 `ask`는 지원되는 시점·스타일과 공용 근접 피해량을 대상으로 합니다. 모델이 제안한 값은 허용된 변경 범위와 현재 리비전을 확인한 뒤 적용합니다. 후보와 재시작한 Player의 빌드 ID, 바인딩, 피해량, DX12 캡처를 검사합니다. `.maha/ask/<요청 ID의 SHA-256>/journal.json`에 사용량과 결과가 남습니다. 실패 시 `recovery`와 현재 리비전을 확인하세요.

### 제작 도구 검증

테스트 프리셋 빌드 후 `ctest --preset windows-build-test -R "editor_authoring|change_journal"`로 장면 편집과 복구를 확인합니다. 아래 추가 검사는 실제 Player 빌드를 포함합니다. `test:native`는 고정된 제안과 WARP를 사용해 모델 호출 없이 실행할 수 있습니다.

```powershell
npm --prefix tools/agent run test:native
Push-Location out
node ../tests/authoring.mjs build/windows-build-test/Debug/maha.exe --play
Pop-Location
```

## Windows x64 개발 환경

Visual Studio C++ 데스크톱 개발 도구, Windows SDK, CMake 및 Node LTS가 필요합니다. 기준 버전과 Luau 리비전은 [도구체인 잠금](toolchain.lock.json)에 있습니다.

```powershell
git clone --depth 1 --branch 0.749 https://github.com/luau-lang/luau.git out/deps/luau
powershell -NoProfile -ExecutionPolicy RemoteSigned -File tools/doctor.ps1
node tools/ci/check.mjs --list
node tools/ci/check.mjs
```

로컬에서는 변경한 기능을 검사합니다. PR에서는 GitHub Actions가 핵심 검사와 변경 영향 검사를 실행합니다. 매일 한국 시간 오전 4시 17분에 main 회귀 검사를 예약합니다. [실행 방법과 GPU 범위, 실패 대응](docs/windows-checks.md)을 확인하세요.

PATH에 CMake가 없으면 Visual Studio에 포함된 `cmake.exe`를 사용합니다. 환경 검사는 `reports/doctor.json`에 실제 도구 경로와 버전을 기록합니다. 도구가 없거나 잠금과 다르면 `E_ENV`와 종료 코드 1을 반환합니다. 개발 및 출시 빌드에는 각각 `windows-development`, `windows-shipping` 프리셋을 사용합니다.

## 모듈 프로젝트 실행

```powershell
$maha = 'out/build/windows-build-test/Debug/maha.exe'
& $maha project create 'out/demo' --preset foundation.lifecycle --target windows-x64 --json
& $maha modules resolve --project 'out/demo' --json
& $maha build --project 'out/demo' --json
& $maha run --project 'out/demo' --json
```

이 프리셋은 네이티브 모듈의 로드·등록·호출·해제를 headless 실행으로 검증합니다. JSON 응답은 stdout에, 진행 로그는 stderr에 기록합니다. `build`가 기록한 실행 파일과 로그는 `out/player-build`에 있습니다.

프로젝트 후보에서 계획을 만든 뒤 고유한 요청 ID로 적용합니다. 같은 요청의 결과를 확인하려면 같은 계획과 ID를 다시 사용합니다.

```powershell
$candidate = Get-Content -Raw 'out/demo/project.maha.json' | ConvertFrom-Json
$candidate.name = 'Foundation lifecycle verification'
$candidate | ConvertTo-Json -Depth 64 | Set-Content -Encoding UTF8 'out/candidate.maha.json'
$planReply = & $maha profile plan --project 'out/demo' --candidate 'out/candidate.maha.json' | ConvertFrom-Json
if ($planReply.status -ne 'succeeded') { throw ($planReply.diagnostics | ConvertTo-Json -Compress) }
$planReply.result | ConvertTo-Json -Depth 64 | Set-Content -Encoding UTF8 'out/change.plan.json'
& $maha change apply --project 'out/demo' --plan 'out/change.plan.json' --request-id 'demo-change-1' --json
```

## Codex 제공자 검증

개발 중 AI 변경 제안을 검증하려면 Codex CLI에 ChatGPT 계정으로 로그인합니다. 기본 모델은 `gpt-6-luna`이며, `MAHA_CODEX_MODEL`로 계정에서 사용할 수 있는 다른 Codex 모델을 선택할 수 있습니다. CLI 자동 검색을 쓸 수 없는 환경에서는 `MAHA_CODEX_EXECUTABLE`에 설치된 네이티브 실행 파일의 절대 경로를 지정합니다.

```powershell
codex login status
npm --prefix tools/agent ci
npm --prefix tools/agent run check
npm --prefix tools/agent test
npm --prefix tools/agent run test:live
```

실제 검증은 로그인한 계정의 Codex 사용량을 사용합니다. 검증 로그에는 작업 ID, Codex 스레드 ID, 선택 모델, 소요 시간과 토큰 사용량이 기록됩니다.

## Codex로 도형 이동 속도 변경

`maha ask`는 `foundation.primitive`에서 이동 속도 배율을 제안받습니다. 후보를 60틱 실행해 이동 결과를 확인한 뒤 적용하고, 새 실행 결과를 후보와 비교합니다.

```powershell
$maha = 'out/build/windows-build-test/Debug/maha.exe'
& $maha project create 'out/primitive-demo' --preset foundation.primitive --json
& $maha build --project 'out/primitive-demo' --json
& $maha ask '도형 이동 속도를 두 배로 바꿔줘' --project 'out/primitive-demo' --request-id 'speed-double-01' --json
& $maha run --project 'out/primitive-demo' --headless --ticks 60 --json
```

결과의 작업 저널 경로에서 제안, 설정 diff, 적용 전후 좌표와 실패 시 복구 결과를 확인할 수 있습니다. 같은 요청 ID를 반복하면 기존 결과를 확인할 수 있습니다. 새 변경에 요청 ID를 다시 사용하면 요청이 거부됩니다.

## Windows 독립 실행본

```powershell
$maha = 'out/build/windows-build-test/Debug/maha.exe'
& $maha project create 'out/shipping-demo' --preset foundation.primitive --json
& $maha build --project 'out/shipping-demo' --configuration shipping --json
& $maha package --project 'out/shipping-demo' --output 'out/MachEngine-Player' --json
```

패키지 폴더 전체를 복사한 뒤 `MachEngine.exe`를 실행하면 기본 장면이 열립니다. 폴더의 `build.json`에서 소스 리비전, 빌드 ID, 도구체인·모듈 잠금·API 해시를 확인할 수 있습니다. 패키지는 새 폴더에 게시됩니다.

첫 통합 인수 검사에는 PowerShell 7과 DX12 장치가 필요합니다. 실제 AI 변경까지 검증하려면 Codex CLI에 ChatGPT로 로그인한 상태에서 다음 명령을 실행합니다.

```powershell
pwsh -File tools/verify-mg1.ps1 -MahaCli $maha -LiveCodex
```

각 실행은 `out/mg1` 아래 새 폴더에 패키지, GPU 캡처, 상태, 변경 저널과 `reports/MG1.json`을 저장합니다. `-LiveCodex`를 생략하면 독립 실행본 등 오프라인 검사 결과를 확인할 수 있고, 실제 변경 검사가 미실행으로 기록됩니다.

## glTF 에셋 가져오기

Windows 개발 빌드에서 `assetcook.exe`로 프로젝트의 glTF/GLB를 cook합니다. 설정은 기본 PBR이며, 툰을 선택할 때는 [재질 variant 스키마](schemas/material/variants.schema.json)에 맞춘 파일을 지정합니다.

```powershell
$assetcook = 'out/build/windows-build-test/tools/assetcook/Debug/assetcook.exe'
& $assetcook cook --project 'out/my-project' --source 'assets/model.gltf'
& $assetcook cook --project 'out/my-project' --source 'assets/model-renamed.gltf' --id '<첫 응답의 asset_id>' --style toon --variants 'assets/variants.json'
& $assetcook roundtrip --project 'out/my-project' --scene 'scenes/start.scene.json'
```

`--source`, `--variants`와 `--scene` 경로는 프로젝트 루트를 기준으로 합니다. 같은 파일을 다시 cook하거나 파일을 옮긴 뒤 기존 `asset_id`를 지정하면 프로젝트에 저장된 ID가 유지됩니다. 성공한 cook은 `.maha/assets`에 에셋 설명, RGBA8 텍스처 mip 및 준비 상태를 저장합니다. 장면의 `mesh_renderer.asset_id`에는 이 ID를 쓸 수 있으며, `roundtrip`은 원본을 유지하고 로드·저장·재로드 결과를 새 파일로 기록합니다.

`asset_cook` CTest는 glTF/GLB, 재질과 skin, 실패 시 이전 cook 결과 보존을 검사합니다. 테스트 결과는 해당 빌드 폴더의 `asset-cook-evidence/<실행 ID>/reports/asset_support.json`에 남습니다.

`animation_pose_palette` CTest는 cook 결과에서 LINEAR·STEP 클립을 읽어 60 Hz 틱의 관절 팔레트, 스키닝 좌표와 소켓을 검사합니다. [CPU 기준 수치](tests/reference/cpu_skin/pose-reference.json)와 실제 측정값은 해당 빌드 폴더의 `animation-evidence/<실행 ID>/reports/pose_palette.json`에 함께 기록됩니다. `maha.animation`의 `animation.pose` 계약은 고정 틱 게임플레이 이벤트로 클립을 선택하며, 캐릭터의 월드 Transform은 이동 모터가 소유합니다.

## 근접 전투

`maha.combat.melee`를 선택한 캐릭터 프로젝트는 `settings.combat.actors`에 장면 엔티티 UUID와 체력을 지정합니다. 기본 규칙은 피해 10, 준비 6틱, 공격 판정 4틱, 회복 12틱입니다. `settings.combat.rules`에서 이 값과 공격 거리, 피격 후 무적 틱을 설정합니다. 커스텀 `settings.combat.script`는 공개 Luau 콜백 `combat_update(frame: CombatFrame): CombatDecision`을 내보냅니다. 조준과 Jolt 판정을 거쳐 적용된 공격·피격·사망은 `maha run --json`의 `combat.events`에서 확인할 수 있습니다.

`settings.combat.animation`에 준비된 `asset_id`, `skin`, `attack_clip`을 지정하면 공격이 승인된 틱에 해당 캐릭터의 애니메이션을 시작합니다. 그리기 단계는 같은 스켈레톤과 스킨을 쓰는 해당 캐릭터의 메시를 이 자세로 그립니다.

`luau_melee_combat` CTest는 같은 입력을 30·60·144 FPS의 샘플 순서로 재생합니다. 실제 Player에서 잘못된 스크립트 후보를 거부하고 기존 리비전을 다시 실행한 결과는 빌드 폴더의 `combat-evidence/<실행 ID>/reports/melee_combat.json`에 저장합니다.

아레나는 `tests/fixtures/arena_rounds/arena.preset.json`으로 프로젝트를 만들고 같은 폴더의 `arena.scene.json`을 프로젝트의 `primitive.scene.json`에 복사해 실행합니다. `maha build --project <프로젝트>` 후 `maha run --project <프로젝트> --json`으로 열 수 있습니다. WASD와 마우스로 이동·조준하고 왼쪽 클릭으로 공격합니다. 승패가 결정되면 R로 같은 창에서 다시 시작합니다. `settings.arena.enemy`에는 `settings.combat.actors` 중 적 캐릭터의 UUID를 지정합니다.

`luau_arena_rounds` CTest는 한 Player에서 머무르거나 공격하는 두 입력 테이프를 재생해 각각 패배·승리 10회와 재시작 20회를 확인합니다. 초기 체력·위치·타이머·구독 수, 이전 월드의 핸들과 콜백 거부, 실제 3인칭 DX12 캡처는 `arena-evidence/<실행 ID>/reports/arena_rounds.json`에서 확인할 수 있습니다.
