# MachEngine

## Windows x64 개발 환경

Visual Studio C++ 데스크톱 개발 도구, Windows SDK, CMake 및 Node LTS가 필요합니다. 기준 버전과 Luau 리비전은 [도구체인 잠금](toolchain.lock.json)에 있습니다.

```powershell
git clone --depth 1 --branch 0.749 https://github.com/luau-lang/luau.git out/deps/luau
powershell -NoProfile -ExecutionPolicy RemoteSigned -File tools/doctor.ps1
cmake --workflow --preset windows-build-test
```

PATH에 CMake가 없으면 Visual Studio에 포함된 `cmake.exe`를 사용합니다. 환경 검사는 `reports/doctor.json`에 실제 도구 경로와 버전을 기록합니다. 도구가 없거나 잠금과 다르면 `E_ENV`와 종료 코드 1을 반환합니다. 개발 및 출시 빌드에는 각각 `windows-development`, `windows-shipping` 프리셋을 사용합니다.
