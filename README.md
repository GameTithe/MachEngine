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

## OpenAI 제공자 검증

```powershell
npm --prefix tools/agent ci
npm --prefix tools/agent run check
npm --prefix tools/agent test
```

실제 요청을 검증할 때는 로컬 환경에 `OPENAI_API_KEY` 또는 `MAHA_OPENAI_API_KEY`와 `MAHA_OPENAI_MODEL`을 설정하고 `npm --prefix tools/agent run test:live`를 실행합니다. 검증 로그에는 작업 ID, 제공자 요청·응답 ID, 모델, 소요 시간과 토큰 사용량이 기록됩니다.
