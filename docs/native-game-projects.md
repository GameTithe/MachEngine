# C++ 게임 프로젝트 열기와 내보내기

MachStudio에서 기존 게임의 장면과 설정을 편집하고 실제 게임을 **게임** 탭에서 실행합니다. 프로젝트 저장소에 게임의 CMake 파일, 소스, 콘텐츠와 버전 핀을 둡니다. 엔진 변경은 별도 엔진 PR을 거쳐 [게임에서 엔진 버전](game-projects.md)을 올리세요.

## 편집 흐름

1. **기존 프로젝트 열기**에서 `project.maha.json`이 있는 폴더를 선택합니다. 인스펙터에서 등록 모델, 색과 변환을 편집합니다. 모델을 바꾸면 게임이 제공한 원본 전용 관절 동작과 호환되지 않을 수 있습니다.
2. **프로젝트 설정**에 게임이 선언한 섹션과 기본값이 표시됩니다. **게임 코드**에서 공개된 Luau 규칙을 수정하거나 C++ 소스 폴더를 열 수 있습니다.
3. 처음 저장하거나 실행할 때 출처를 확인하고 **이 프로젝트를 열어 둔 동안 허용**을 누릅니다. 프로젝트의 CMake 및 C++ 코드가 현재 사용자 권한으로 실행됩니다. 닫거나 다른 프로젝트로 전환하면 허용이 해제됩니다. AI, MCP와 프로젝트 파일로는 권한을 설정할 수 없습니다.
4. Ctrl+S로 저장합니다. 최초 빌드는 시간이 걸리고 이후 장면이나 설정만 수정하면 빌드한 프로그램을 재사용합니다. 후보 데이터로 숨긴 Player를 실행해 확인한 뒤 저장합니다. 실패하면 마지막 저장본을 유지합니다.
5. F5로 실행하고 **게임** 탭의 화면을 클릭해 키보드 입력을 전달합니다. F6으로 일시정지한 뒤 F7로 한 틱을 진행하거나 F5로 재개합니다. Shift+F5로 정지하고 장면 편집으로 돌아갑니다. 게임별 조작과 진행 저장 정책은 게임 프로젝트에서 구현합니다.
6. 저장 후 **프로젝트 설정 → Windows 내보내기**를 누릅니다. **결과 폴더 열기**에서 실행 폴더, ZIP과 `export.json`을 확인합니다. 배포할 때는 ZIP을 풀어 전체 폴더를 유지하세요. 실행 파일 옆의 `game.maha.json`, 에셋과 라이선스가 필요합니다.

## 프로젝트 계약

`settings.project_sections["studio.game"]`에 `version: 1`과 `data`를 둡니다. 아래는 data의 예입니다.

```json
{
  "target": "MyGame",
  "positive_x_right": true,
  "fields": [
    { "group": "경기", "key": "duration", "label": "제한 시간", "type": "integer", "min": 5, "max": 90, "default": 30 }
  ],
  "values": { "duration": 30 },
  "roles": {}
}
```

- `fields`는 최대 128개입니다. 수치형 `integer`와 `number`는 최솟값·최댓값, `choice`는 0부터 시작하는 인덱스와 `options`가 필요합니다. `boolean`, 24비트 RGB 정수 `color`, 8 KiB 이내의 UTF-8 소스 `luau`도 지원합니다. 실제 게임이 값의 의미와 규칙 평가 방식을 정의합니다. 선택 항목 `positive_x_right`는 게임과 장면 뷰의 가로 방향을 맞춥니다.
- 게임 카메라가 뷰 행렬의 한 축을 반전하면 `RenderSnapshot::reflected_view`도 `true`로 설정하세요. 렌더러가 화면의 앞면 판정과 양면 조명을 보정합니다. 모델의 인덱스 순서는 유지하며 그림자 패스에는 카메라 반전을 적용하지 않습니다.
- `roles`는 이름을 키로 사용합니다. 각 값에 장면 UUID `entity`, 삭제 가능 여부를 결정하는 `required`, 원본 모델의 AssetDB 키 `original_key`를 넣습니다. 같은 엔티티를 중복 연결할 수 없습니다. 선택 항목 `ground`에 `min_scale`, `max_scale`을 지정하면 편집기는 지면 이동, Z축 회전, 균일 크기로 조작합니다. 게임은 부모 변환을 포함한 실제 월드 값과 충돌 조건을 검증해야 합니다.
- 게임의 CMake가 전달된 `MAHA_ENGINE_ROOT`를 사용해 `<target>PIE`와 `<target>` 두 프로그램을 Release x64로 만듭니다. 두 프로그램이 같은 게임 코드와 `maha_game_content`를 사용하고, 편집기용 실행 파일은 [native_studio.hpp](../apps/player/native_studio.hpp)로 입력·틱·캡처와 창을 연결합니다. SDK의 `maha_number_rule`로 제한된 Luau 수치 함수를 평가할 수 있습니다.
- [GameContent](../apps/player/game_content.hpp)는 `--mach-content`로 받은 문서를 읽습니다. 배포 시에는 실행 파일 옆의 문서를 사용합니다. 필수 모델, 종속 자식, 일반 배경과 프로젝트 값을 게임에 전달합니다. 게임은 `--hidden --frames 2 --capture … --mach-report …`에서 실제 화면과 실행 결과를 기록해야 합니다. 장면과 설정이 같아도 빌드 입력이 바뀌면 다시 컴파일합니다. 자동 추적하는 경로는 `src`, `include`, `Audio`, `cmake`, 최상위 `CMakeLists.txt`, `CMakePresets.json`과 `engine.maha.json`입니다.
- 편집기 에이전트는 설정 범위, 역할과 선택 객체를 확인하고 설정 및 장면 변경을 제안합니다. 자연어 제안에서 Luau 항목은 읽기 전용입니다. 기존 예제의 전투 스크립트와 퀵 세이브는 이 게임 모듈에 적용하지 않습니다.
- 실시간 게임은 입력을 읽기 전에 [FramePacer](../apps/player/frame_pacer.hpp)의 `wait()`를 호출해 프레임 간격을 유지할 수 있습니다. 예를 들어 `FrameRate{60}`은 초당 60프레임을 목표로 하고 `FrameRate{0}`은 오프라인 캡처를 위한 대기 없는 실행에 사용합니다.
- [프로젝트 Wiki](project-wiki.md)를 연결하면 `game.values.` 뒤에 게임이 선언한 필드 이름을 붙여 기획 대조에 사용할 수 있습니다. 자동 기록과 AI 자료 공유는 각각 설정합니다.

## 명령줄 확인

소스와 빌드 구성을 신뢰하는 프로젝트에 한해서만 다음 명령을 실행하세요. 두 명령 모두 실제 Player를 숨긴 상태로 검사합니다. 일반 프로젝트 열기에는 실행 허용 옵션이 필요 없습니다.

```powershell
maha.exe game build  --project D:\Games\MyGame --trust-native --gpu-debug --json
maha.exe game export --project D:\Games\MyGame --trust-native --gpu-debug --json
```

`.maha/runtime`에는 검증한 콘텐츠 해시별 문서와 빌드·실행 로그가 남습니다. 성공한 내보내기는 `Exports/Windows`에 새 폴더로 게시되며 이전 내보내기를 덮어쓰지 않습니다. `--software-dx12`는 개발용 WARP 검사이며 실제 GPU 검증으로 인정하지 않습니다.
