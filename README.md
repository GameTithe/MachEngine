# MachEngine

## Windows x64 개발 환경

Visual Studio C++ 데스크톱 개발 도구, Windows SDK, CMake 및 Node LTS가 필요합니다. 기준 버전과 Luau 리비전은 [도구체인 잠금](toolchain.lock.json)에 있습니다.

```powershell
git clone --depth 1 --branch 0.749 https://github.com/luau-lang/luau.git out/deps/luau
powershell -NoProfile -ExecutionPolicy RemoteSigned -File tools/doctor.ps1
cmake --workflow --preset windows-build-test
```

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
