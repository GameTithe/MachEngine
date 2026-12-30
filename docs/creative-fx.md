# 자연어로 만드는 전투 이펙트

`trigger: "slash"`는 플레이어 Luau의 `slash`가 켜지는 순간 발동한다. 기본 게임 로직은 이 신호를 보내지 않는다. 좌클릭과 연결하려면 같은 요청에서 `slash = frame.attack_pressed`를 설정한다. 유효한 공격이 시작될 때마다 재생하려면 `attack_started`를 선택한다.

“청록 수정 한손검을 휘두르면 금빛 파편이 번지는 초승달을 그려 줘. 반초 동안 보여 줘.”

이 요청에는 로컬 `slash`를 권장한다. 궤적과 검날 폭을 직접 조정할 수 있고 같은 입력으로 다시 만들 수 있다. 낙뢰, 섬광, 오라, 불꽃도 기본 연출을 조합한다. “돌고래 모양의 물줄기가 바닥으로 잠수한 뒤 파문이 퍼져야 해”처럼 새로운 움직임이 필요하면 `custom`으로 별도 그래프를 만든다.

## Studio에서 사용하는 값

위 요청을 [제작 계획](../tools/creative/plan.py)의 `effects`에 넣는 예시다. Studio가 발동 조건별로 최대 한 개씩 적용한다.

```json
[
  {
    "trigger": "slash", "style": "slash", "color": "#29E9DB", "accent": "#FFBF54",
    "duration": 0.5, "arc": 158, "tilt": 24, "intensity": 1, "density": 1, "seed": 26041
  }
]
```

| style | 기본 길이(초) | 기본색 | 구성 |
|---|---:|---|---|
| slash | 0.50 | #29E9DB | 검날과 잔상에 서로 다른 곡률과 시차를 주고 호를 따라 파편을 뿌린다. |
| burst | 0.60 | #51CBFF | 흩어지는 수정 조각과 섬광을 충격파가 감싼다. |
| lightning | 0.70 | #628EFF | 낙뢰가 분기하고 지면에 전류와 고리가 번진다. |
| aura | 1.60 | #60F2CF | 발밑의 두 원과 나선형 상승 궤적 세 줄을 조합한다. |
| fire | 1.00 | #FF6629 | 16프레임으로 만든 불꽃과 불씨가 함께 올라간다. |
| custom | 0.80 | #29E9DB | `prompt`에 1~1600자로 설명한 연출을 ChatGPT와 AetherFX MCP가 제작한다. |

- `trigger`는 게임 로직의 검격(`slash`), 플레이어의 공격 시작(`attack_started`), 명중(`hit`), 처치(`death`), 시작(`startup`) 중 하나다. 명중과 처치는 대상 위치에서 재생한다. 시작할 때만 `loop: true`가 가능하다. `{"trigger":"slash","style":"remove"}`로 해당 연결을 해제한다.
- `color`와 `accent`는 sRGB `#RRGGBB`로 지정한다. 보조색 기본값은 #FFBF54다. `duration`은 0.15~3초, `intensity`와 `density`는 각각 0.25~2배, `seed`는 0~2147483647 정수다. `slash`에만 호의 각도 `arc` 65~220°, 기울기 `tilt` −60~60°를 지정할 수 있다.
- `scale`은 0.1~5배다. `offset`은 기준점에서 월드 축으로 더할 [X, Y, Z] 미터이며 각 성분은 ±1000 이내다. 생략하면 확대해도 검격의 손잡이 높이 1.15m와 폭발 중심 높이 1.05m가 유지된다. AetherFX의 전방 −Z, 상단 +Y는 마하의 기본 전방 +X, 상단 +Z로 변환된다.
- `custom`에는 생성 계획의 추가 ChatGPT 사용 동의(`allow_art`)와 Codex의 ChatGPT 로그인이 필요하다. [기존 제작기](../tools/vfx/author.py)가 임시 세션에서 전용 MCP 도구만 사용한다. 연출 설명과 색·강도·밀도·시간·시드·발동 조건을 보낸다. 프로젝트나 첨부 파일은 이 경로로 보내지 않는다. 설명에 비공개 내용을 넣지 않는다. 색과 연출은 생성 지시이므로 같은 시드로 재요청해도 그래프가 달라질 수 있다. 생성 뒤 재생 시간과 시드를 맞춘다.

## 저장과 검증

[설치 안내](../tools/vfx/install.md)에 따라 AetherFX CLI와 전용 Python 환경을 설치한다. 기본 경로는 `$HOME/MachAI/AetherFX`이며 다른 경로는 `MAHA_AETHERFX_ROOT`로 지정한다. 로컬 다섯 종류는 설치 뒤 네트워크 없이 생성된다.

1. [fx.validate](../tools/creative/fx.py)가 허용 키와 범위를 검사한다. 개별 프로세스의 `fx.generate(spec, output)`가 빈 작업 폴더에서 [레이어와 키프레임](../tools/creative/fx_graph.py)을 만들거나 맞춤 그래프를 받는다. 검격 발동은 이 공통 제작 단계에서만 `attack_started`로 전달한다.
2. 외부 경로·과도한 리소스·4 MiB 초과·미지원 볼륨과 후처리를 거부한다. 60Hz 시뮬레이션에서 파티클 누락, 요청과 다른 재생 시간, 빈 대표 화면을 검사하고 통과하면 `effect.json`과 `preview.png`를 남긴다. 데칼은 지면을 켜고 확인한다.
3. [제작 워커](../tools/creative/worker.py)가 결과를 다시 해시해 `assets/vfx/<sha256>.json`으로 보관한다. [Studio](../apps/studio/creation.cpp)가 `settings.combat.effects`에 시작 이벤트 또는 `player_` 접두어를 붙인 전투 이벤트를 연결한다. 기존 [수동 작업창](../tools/vfx/WORKBENCH.md)의 카탈로그는 유지한다. 플레이어 검격 슬롯이 있으면 기본 검격과 중복 재생하지 않는다.

## 같은 검격을 네 방식으로 비교

A~C는 모두 위 요청과 0.5초, 시드 26041을 사용했다. B는 설치 예제 `sword_strike`의 섬광과 파편을 재채색하고 `spark_amount=2.6`, `flash=2.4`, `spark_speed=1.1`을 적용했다. D는 기존 기본 검격 그대로다.

| 방식 | 제작·검수 시간 | CPU p95 | 최대 정점 | 관찰 |
|---|---:|---:|---:|---|
| A. 로컬 그래프 직접 구성 | 0.869초 | 0.164ms | 3,264 | 검날, 금빛 파편, 잔상이 같은 호를 따른다. 3개 레이어와 5개 조절값을 남긴다. |
| B. 기존 예제 조정 | 0.732초 | 0.054ms | 300 | 명중 섬광과 파편은 빠르게 만들 수 있지만 베는 호가 없다. |
| C. ChatGPT 맞춤 그래프 | 116.47초 | 0.068ms | 1,338 | 독자적인 4개 레이어와 16개 조절값을 만들었다. 결과와 응답 시간이 가변적이다. |
| D. 내장 검격 | 기존 코드 | 0.005ms | 192 | 단순한 호가 12틱 동안 나타난다. 금빛 파편이 없다. |

A와 B는 3회 중앙값이며 31프레임, 6개 시점과 대표 화면 렌더를 포함한다. 평소의 제작과 단일 미리보기 검사까지만 측정하면 각각 0.238초와 0.159초였다. C는 실제 ChatGPT 로그인으로 완성된 제작기 경로를 한 번 측정했다. 설치·코드 작성·게임 로딩 시간은 제외했다.

Windows에서 같은 카메라로 `vfx::Session`과 `Dx12Renderer`를 호출하는 별도 실행 파일로 확인했다. RTX 5070, 768×480, DX12 디버그 레이어를 사용했다. 검격별 32프레임의 CPU p95는 단일 효과의 시뮬레이션과 그리기 목록 작성 비용만 나타낸다. GPU 시간이나 게임 전체 프레임률은 측정하지 않았다. 다른 연출을 포함한 402프레임에서 DX12 검증 오류, 인스턴스 누락, 정점 잘림은 없었다. 이 비교에서 뒤집힌 불꽃 스프라이트와 텍스처 없는 잔상의 딱딱한 테두리도 확인해 [그리기 코드](../engine/vfx/draw.cpp)를 수정했다.

## 회귀 검사

아래 명령은 저장소 루트의 PowerShell에서 실행한다. 마지막 명령은 VFX를 포함한 Windows Release 테스트 빌드가 필요하다. 자동 검사는 맞춤 제작의 네트워크 호출을 생략하고 실제 AetherFX로 지면 데칼의 대표 화면과 재생 시간 조정을 검사한다.

```powershell
$fxRoot = $env:MAHA_AETHERFX_ROOT ?? "$HOME/MachAI/AetherFX"
& "$fxRoot/.venv/Scripts/python.exe" -E -s -X utf8 -m unittest -v tools.creative.test_fx
& "$fxRoot/.venv/Scripts/python.exe" -E -s -X utf8 -m unittest discover -s tools/vfx -p 'test*.py'
& "./out/build/windows-build-test/Release/vfx_session_tests.exe" "$fxRoot/examples/effects" all
```
