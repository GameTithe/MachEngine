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

## 첫 DX12 장면 실행

```powershell
$maha = 'out/build/windows-build-test/Debug/maha.exe'
& $maha project create 'out/primitive' --preset foundation.primitive --target windows-x64
& $maha build --project 'out/primitive' --configuration shipping
& $maha run --project 'out/primitive'
& $maha run --project 'out/primitive' --headless --ticks 60 --capture 'out/frame-60.bmp'
& $maha package --project 'out/primitive' --output 'out/primitive-player'
```

`run`은 DX12 창에서 삼각형과 Luau로 Y축을 따라 움직이는 큐브를 표시합니다. 패키지의 `MachEngine.exe`로 같은 장면을 실행할 수 있습니다. `--headless --capture`를 지정하면 숨겨진 창에서 GPU로 렌더링하고 해당 tick의 BMP와 상태를 기록합니다. `tests/primitive_integration.cmake`를 빌드된 `maha.exe`의 절대 경로로 `cmake -DMAHA_CLI=<경로> -P <스크립트 경로>`로 실행하면 Windows 실행본, 프레임과 상태, 복구 검증 결과를 현재 디렉터리의 `primitive-integration-*` 아래에 저장합니다.

## 프로젝트 변경 적용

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
