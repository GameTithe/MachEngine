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
