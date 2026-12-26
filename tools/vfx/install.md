# Windows x64 AetherFX 설치

PowerShell 7.4 이상, Git, Visual Studio C++ x64 도구와 Windows SDK, Visual Studio용 CMake 도구(CMake 3.28 이상 및 Ninja), uv, Codex CLI가 필요하다. 원본 저장소, CMake 의존성, Python 패키지를 내려받을 때 네트워크를 사용한다.

```powershell
pwsh -NoProfile -File tools/vfx/install.ps1
codex mcp get aetherfx
```

[AetherFX 고정 리비전](https://github.com/holokat/AetherFX/tree/78d0ff693e31b4416b8ccddc8c3797e6c14a831e)을 기본 `$HOME/MachAI/AetherFX`에 설치한다. 다른 경로를 쓸 때는 설치, 엔진 빌드, MachStudio 실행에 같은 절대 경로를 사용한다.

```powershell
$env:MAHA_AETHERFX_ROOT = "D:\MachAI\AetherFX"
pwsh -NoProfile -File tools/vfx/install.ps1
```

- `-RuntimeOnly`는 CLI와 C ABI 런타임을 빌드하고 배포용 고지 파일을 생성한다. uv와 Codex 없이 사용할 수 있다.
- `-SkipCodex`는 개발 도구와 로컬 MCP 통신까지 검증하고 Codex 설정을 유지한다.
- `-Root`는 이번 설치에만 적용한다. 기존 체크아웃의 리비전이나 소스가 다르면 그대로 두고 중단한다. 재빌드 전에는 AetherFX를 사용 중인 작업창과 세션을 닫는다.

## 확인

설치기는 `fire_aoe.json`의 CLI 유효성 검사 후 전용 Python 3.12 가상환경에 AetherFX Studio와 MCP, 영상 입력용 PyAV를 설치한다. `install_probe.py`가 DLL ABI, 스튜디오 상태, 실제 stdio MCP 연결, 한글 경로 저장과 다시 읽기, PNG 렌더링을 검사한다. 이 검증에는 모델 호출이 없다.

```powershell
$fx = $env:MAHA_AETHERFX_ROOT ?? "$HOME/MachAI/AetherFX"
& "$fx/.venv/Scripts/python.exe" -X utf8 tools/vfx/install_probe.py $fx
& "$fx/.venv/Scripts/aetherfx-studio.exe" --binary "$fx/build/bin/aetherfx.exe" --host 127.0.0.1 --generator none
```

마지막 명령은 필요할 때만 사용하는 로컬 웹 스튜디오다. Codex는 현재 프로필(`CODEX_HOME`)의 `aetherfx` stdio 서버를 새 세션에서 직접 시작한다. 같은 이름으로 다른 설정이 있으면 설치기가 덮어쓰지 않는다. 이 설치로 추가한 서버 등록을 해제할 때는 같은 프로필에서 `codex mcp remove aetherfx`를 실행한다.

일반 Codex 세션에서 호출하는 서버는 원본 AetherFX 도구를 제공하며 로컬 파일을 읽고 저장할 수 있다. MachStudio에서 AI로 이펙트를 만들 때는 작업별 임시 폴더에서 별도의 제한된 MCP 서버를 실행한다. 참고 이미지 분석은 Codex가 담당한다. 원본 AetherFX의 `analyze_reference` 기본값은 모의 분석기다.

## 배포 파일

헤더는 `src/capi/include/aetherfx/aetherfx.h`에 있다. 런타임 파일 `build/src/capi/libaetherfx.dll`과 `build/src/capi/LICENSE-AetherFX.txt`를 함께 배포한다. Python 환경과 Codex는 제작 단계에만 사용한다.
