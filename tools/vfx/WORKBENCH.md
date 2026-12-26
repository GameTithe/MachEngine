# MachFX 이펙트 작업창

[Windows용 AetherFX 설치](install.md) 후 프로젝트를 열고 MachStudio의 **이펙트 작업창 열기**를 누른다. 첫 실행에서는 로컬 `lightning_strike` 예제를 보여준다. 기존 작업이 있으면 최근 시안을 다시 연다. 사용자가 등록을 승인하기 전까지 프로젝트 파일은 바뀌지 않는다.

## 콘티와 제작 진행 상황

- 콘티와 Codex 시안에는 항상 [이펙트 단독 지침](prompts/common.md)을 적용한다. 참고 자료에 무기·인물·소품·배경이 있어도 빛, 궤적, 파편 등 효과만 만들도록 요청한다. [4컷 콘티](prompts/storyboard.md)는 검은 배경과 고정 구도로 생성한다. [시안 제작](prompts/authoring.md)과 [검수](prompts/review.md)에서도 불필요한 형상을 점검한다. 생성 결과에 원치 않는 물체가 남았는지는 직접 확인한다. 기존 이미지와 잠긴 레이어는 유지한다.
- 완성한 콘티는 왼쪽 참고 자료 영역을 눌러 확대한다. **콘티 기록**에서 현재 프로젝트의 `boards` 폴더에 저장된 PNG를 다시 열 수 있다. 다시 열기만 하면 ChatGPT를 호출하지 않는다.
- 하단에는 작업 단계와 전체 경과 시간(분·초)이 표시된다. AI 응답 대기 중에는 막대가 움직이고, Codex에서 도구를 호출하면 최근 작업을 표시한다. 모델이 완료율을 제공하지 않으므로 이 구간에는 백분율이 없다.
- 로컬 렌더 구간은 시간별 프레임, 6방향, 대표 이미지의 합계를 기준으로 진행률을 계산한다. 예를 들어 시간별 프레임이 31장이면 총 38장이다. 이 수치는 해당 렌더 작업의 진행률이다.

## 처음 효과 연결하기

1. **로컬 예제**에서 `sword_strike`를 선택하고 **예제 렌더**를 누른다. 다른 AetherFX JSON은 **JSON 열기**로 가져온다.
2. **재생**에서 속도와 프레임을 조절하고 **시간별 컷**과 **6방향**으로 형태를 확인한다. 비교하려면 첫 시안에서 **비교 기준 지정**을 누르고 두 번째 시안을 연 다음 **비교**를 선택한다. 두 시안은 같은 경과 시간을 기준으로 재생한다.
3. **레이어 및 속성**에서 표시 여부를 바꾸고, 속성 목록의 `Element hue`를 선택해 슬라이더로 색상을 조정한다. **수정본 렌더**는 새 시안을 만든다. **시안 기록**에서 이전 시안을 선택해 다시 편집하거나 등록할 수 있다.
4. **게임에 연결**의 ID에 `sparks`를 쓰고 **명중 · 대상**을 선택한다. 이 예제에는 자체 높이가 있으므로 처음에는 위치를 모두 0으로 둔다. **시안 승인 및 등록**에서 확인하면 같은 ID의 연결이 교체된다. 다른 ID를 입력하면 두 버전을 함께 배치할 수 있다.
5. MachStudio에서 편집 중인 장면을 저장하고 **목록 새로고침** 후 F5로 실행한다. 공격이 명중했을 때 대상에 효과가 나오는지 확인한다. 명중 이벤트가 없는 프로젝트는 **시작 · 월드 원점**과 **시작 시 반복**으로 먼저 확인할 수 있다.

작업창의 **등록 목록**에서 **불러오기**를 누르면 해당 효과와 발동 조건을 편집한다. **켜기·끄기**는 연결을 일시 정지하거나 사용한다. **연결 해제**는 목록에서만 제거한다. 같은 원본을 참조하는 다른 ID나 시안 기록은 유지된다.

| 발동 조건 | 기준 위치 | 반복 |
|---|---|---|
| 시작 | 월드 원점 | 선택 가능 |
| 공격 시작 | 공격자 | 한 번 |
| 명중 | 피격 대상 | 한 번 |
| 사망 | 사망 대상 | 한 번 |

위치 값은 기준 위치에서 더할 월드 좌표 오프셋이다. 단위는 m이고 높이는 Z다. 각 축은 −1000~1000, 크기는 0.01~100을 허용한다. 실제 게임에서 카메라, 깊이 가림, 재질, 색과 성능을 다시 확인한다. 작업창의 시간별 컷과 오버드로는 AetherFX 자체 렌더러의 결과다.

## Codex로 만들기

`codex login`으로 ChatGPT에 로그인한다. 예제 및 로컬 편집은 로그인 없이 동작한다. 콘티와 시안 생성을 선택할 때마다 전송할 입력을 확인한다. ChatGPT 구독 한도를 사용하며 별도 API 키를 요구하지 않는다.

- 연출 방향을 쓰거나 참고 자료를 고른다. PNG·JPEG·WebP·GIF 이미지를 지원한다. MP4·MOV·WebM은 60초 이하 영상에서 최대 6개 프레임을 추출한다. 오디오는 전송하지 않는다. 왼쪽 참고 자료를 클릭하면 크게 볼 수 있다.
- **ChatGPT로 4컷 콘티 만들기**는 선택 단계다. 응축, 발동, 충격, 소멸을 한 장으로 시각화한다. 콘티가 마음에 들면 참고 자료로 둔 채 **Codex로 시안 생성**을 누른다. 다시 만들거나 참고 자료를 해제할 수도 있다.
- 기존 시안을 수정할 때는 **선택한 시안을 바탕으로 수정**을 켠다. 유지할 레이어의 **잠금** 칸을 클릭한다. 해당 레이어의 노드, 연결된 공용 리소스, 관련 컨트롤, 시드와 타이밍이 바뀌면 저장을 거절한다. 아직 렌더하지 않은 조절값은 **수정본 렌더**로 먼저 검수한다.
- Codex는 전용 임시 폴더의 AetherFX MCP 세션에서 그래프를 편집한다. 시안 생성에 동의하면 해당 실행에서만 [허용된 편집 도구 30개](author_tools.py)를 승인한다. 셸과 로컬 이미지 탐색, 외부 앱은 사용하지 않는다. 모델이 프레임과 시간별 미리보기 이미지를 받는다. 마지막 변경 후 실제 `render_preview` 이미지가 반환된 후보만 저장할 수 있다. 원본은 보존한다. 새 시안이 나오면 직접 검수하고 게임에 연결한다.

요청 예시

> 공격이 닿는 순간 얇은 청록색 불꽃이 오른쪽 위로 튀고 0.1초 후 작은 불씨만 아래로 떨어지게 해줘. 섬광은 두 프레임 이내로 끝내고 적의 윤곽을 가리지 않도록 해줘.

## CLI

저장소 루트의 PowerShell 7에서 실행한다. `$project`는 `project.maha.json`이 있는 프로젝트 루트로 바꾼다.

```powershell
$fx = $env:MAHA_AETHERFX_ROOT ?? "$HOME/MachAI/AetherFX"
$python = "$fx/.venv/Scripts/python.exe"
$project = "C:/Games/Arena"
$cli = "tools/vfx/pipeline.py"
& $python -X utf8 tools/vfx/studio.py --project $project
```

다음 예제는 로컬에서만 실행한다. 등록 승인은 `--approve`로 표시한다.

```powershell
& $python $cli --project $project examples
$draft = & $python $cli --project $project draft --example sword_strike --control hue -110 | ConvertFrom-Json
& $python $cli --project $project publish --revision $draft.revision --id sparks --trigger hit --offset 0 0 0 --scale 1 --approve
& $python $cli --project $project list
& $python $cli --project $project disable --id sparks --approve
& $python $cli --project $project enable --id sparks --approve
```

`draft`와 `publish`는 `--example`, `--revision`, `--source` 중 하나를 받는다. `--trigger` 값은 `startup`, `attack_started`, `hit`, `death` 중 하나다. `--loop`는 `startup`에서만 사용한다. 연결을 해제하려면 `remove --id sparks --approve`를 사용한다.

아래 두 명령의 `--send`는 ChatGPT 전송과 구독 한도 사용을 명시한다. 콘티 파일을 확인하고 두 번째 명령을 실행한다.

```powershell
$board = & $python $cli --project $project concept --direction "청록색 불꽃이 부채꼴로 퍼지는 검격" --send | ConvertFrom-Json
& $python $cli --project $project author --reference $board.storyboard --direction "콘티대로 0.6초 안에 소멸" --send
```

## 파일과 제한

- 작업 이력은 `$HOME/MachAI/VFXWorkbench/<프로젝트 경로 해시>`에 남는다. 등록한 효과는 `assets/vfx/manifest.json`과 `assets/vfx/<sha256>.json`으로 관리한다. 작업창의 전송 요청·콘티·프리뷰는 프로젝트에 복사하지 않는다.
- 등록 ID는 영문·숫자·밑줄·하이픈을 조합한 1~64자다. 대소문자를 구분하며 최대 32개를 등록한다. 등록 목록이 바뀌었다는 메시지가 나오면 **새로고침** 후 내용을 비교하고 다시 시도한다.
- AetherFX 0.1.0의 절차형 텍스처 및 기본 메시를 사용하는 독립 JSON을 지원한다. 외부 파일 참조와 리소스 할당량을 바꾸는 컨트롤은 허용하지 않는다. 기본 예제 중 `meteor`는 파티클 한도를 변경하므로 제외한다.
- 한 원본은 최대 4 MiB, 길이 120초, 256개 노드, 총 65,536개 파티클, 텍스처 4,194,304픽셀까지다. 검수용 시간별 렌더는 최대 60 fps, 73프레임으로 제한한다. 긴 효과는 샘플 간격이 넓어진다.

모델 호출 없이 작업창, CLI, 프로젝트 등록과 실제 MCP 렌더를 검사한다.

```powershell
& $python -X utf8 -m unittest discover -s tools/vfx -p "test_*.py" -v
```
