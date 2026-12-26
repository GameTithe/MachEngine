# Windows x64 이펙트 재생

[설치](../../tools/vfx/install.md) · [제작과 등록](../../tools/vfx/WORKBENCH.md) · [엔진 시작](../../README.md)

## 게임에 붙는 과정

1. MachStudio의 이펙트 작업창에서 검수한 시안을 승인하면 프로젝트의 `assets/vfx/manifest.json`에 연결이 생긴다. 원본은 같은 폴더에 SHA-256 이름의 JSON으로 저장된다. `maha asset list`의 `result.vfx`로 확인한다. 등록 목록에 오류가 있으면 `vfx_error`를 확인하고 작업창에서 문제가 있는 항목을 끄거나 교체한다.
2. 장면 프로젝트에 활성 연결이 있으면 `maha build`가 해당 Player에 AetherFX를 링크하고 DLL과 고지 파일을 함께 준비한다. 활성 연결이 없는 Player는 SDK 없이 빌드할 수 있다. 첫 등록과 마지막 비활성화 때 기존 Player를 다시 빌드한다.
3. 재생을 시작할 때 Player가 원본 무결성과 자원 한도를 검증한다. 같은 원본은 한 번만 컴파일하고 발동할 때마다 별도 시뮬레이션을 만든다. 실행 중 수정한 설정은 다음 실행에 반영한다.
4. 게임 틱이 진행될 때 효과도 전진한다. 일시정지와 프레임 재표시는 시간을 바꾸지 않는다. 라운드를 다시 시작하면 이전 효과를 비우고 시작 효과만 다시 발동한다.
5. Windows 패키지는 활성 연결과 원본, `libaetherfx.dll`, `LICENSE-AetherFX.txt`를 포함한다. 최종 사용자는 AetherFX, Python, Codex 설치나 로그인이 필요 없다.

## 위치와 발동 시점

| manifest의 trigger | 발생 시점 | 위치 |
|---|---|---|
| `startup` | 재생 시작, 라운드 재시작 | 월드 원점 |
| `attack_started` | 근접 전투에서 공격이 시작된 틱 | 공격자 |
| `hit` | 명중이 확정된 틱 | 피격자 |
| `death` | 사망이 확정된 틱 | 사망한 캐릭터 |

전투 연결은 해당 이벤트가 있는 장면에서 플레이어와 적 모두에 적용된다. 발동 당시 캐릭터의 월드 위치를 기준으로 한다. 검의 소켓 추적과 실제 충돌 지점 부착은 지원하지 않는다. AetherFX의 Y축이 높이, −Z축이 전방이며 마하의 Z축이 높이, +X축이 기본 전방이다. 전투 시에는 공격 방향으로 회전한다. 위치 오프셋은 월드 축을 따라 m 단위로 더하고 크기는 효과에만 적용한다.

## 렌더링과 예산

- 제작창은 AetherFX 자체 렌더러로 시간별 이미지와 6방향을 보여준다. 게임에서는 AetherFX CPU 시뮬레이션 결과를 마하의 DX12 장면 깊이와 카메라에 맞춘다. 실제 색감, 가림, 광량과 성능은 F5에서 판정한다.
- 절차형 텍스처, 애니메이션 스프라이트, 리본, 빔, 기본 메시, 평면 데칼과 점·스폿 광원을 그린다. 재질과 후광은 마하 셰이더로 근사한다. 볼륨 레이마칭, 외부 파일, 화면 흔들림과 히트 스톱은 이 경로의 재생 대상에서 제외된다.
- 프로젝트당 최대 32개 연결을 저장한다. 동시에 최대 64개 인스턴스를 재생하고, 인스턴스가 복사하는 텍스처 합계는 16,777,216픽셀까지 허용한다. 한도를 넘는 새 발동은 생략한다. 프레임당 최대 120만 정점, 2,048개 배치, 광원 8개를 처리한다.
- `maha run` 결과의 `vfx.started`에서 ID별 시작 횟수를 확인한다. `active`, `peak`, `dropped`, `truncated_frames`로 동시 재생, 발동 생략, 프레임 제한을 확인한다. 겹치는 효과가 많을 때는 파티클 수와 텍스처 해상도, 효과 길이를 줄인다.

## 검증

저장소 루트에서 Visual Studio의 C++ 도구와 CMake가 있는 PowerShell 7로 실행한다. SDK가 필요한 테스트만 선택적으로 켤 수 있다.

```powershell
cmake --preset windows-build-test -DMAHA_WITH_AETHERFX=ON
cmake --build --preset windows-build-test --target vfx_catalog_tests vfx_session_tests dx12_vfx_tests
ctest --preset windows-build-test -R "vfx"
$fx = $env:MAHA_AETHERFX_ROOT ?? "$HOME/MachAI/AetherFX"
& out/build/windows-build-test/Debug/vfx_session_tests.exe "$fx/examples/effects" all
```

아래 통합 검사는 DX12 장치와 Node.js, AetherFX 설치가 필요하다. `out/` 아래 별도 프로젝트에 네 효과를 등록하고 MachStudio 재생과 정지, GPU 디버그 캡처, 601틱 전투 리플레이를 검사한다. 복사본에서 원본이 바뀌면 `E_VFX_ASSET`, 마지막 효과를 끄고 기존 Player를 재사용하면 `E_BUILD_STALE`가 발생하는지도 확인한다. ChatGPT에는 요청하지 않는다.

```powershell
cmake --preset windows-development
cmake --build --preset windows-development --config Release --target maha MachStudio
node tests/studio_vfx.mjs
```

## 배포 확인

같은 프로젝트의 배포본을 만들 때는 아직 존재하지 않는 출력 경로를 사용한다. 완성된 폴더 전체를 복사한다.

```powershell
$project = "C:/Games/Arena"  # 검수할 프로젝트 폴더
$cli = "out/build/windows-development/Release/maha.exe"
& $cli build --project $project --configuration shipping
& $cli package --project $project --output "out/Windows-Game"
```
