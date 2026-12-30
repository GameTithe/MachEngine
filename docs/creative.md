# 자연어로 플레이어와 전투 장면 만들기

**MachStudio → AI 어시스턴트**에서 원하는 장면과 조작을 함께 설명한다. 대화가 기존 편집기 명령과 같은 프로젝트 상태를 읽고 모델, 동작, 이펙트 제작과 게임 로직을 하나의 변경으로 계획한다. 제작 과정에서 원화 작업창이나 Blender를 따로 열 필요가 없다.

## 한 번에 만들기

1. `MachStudio.cmd`로 실행하고 **3인칭 · 툰** 액션 프로젝트를 연다. 플레이를 정지하고 편집 중인 장면과 Luau를 저장한다.
2. **AI 어시스턴트 → 검과 공격 동작 만들기**로 예시를 불러오거나 아래 요청을 입력하고 **Ctrl + Enter**를 누른다.
3. 제작 단계와 DX12 검증 결과를 확인한다. **결과 플레이** 또는 **F5**로 게임을 연다. W로 접근하고 왼쪽 버튼으로 공격한다. **Shift + F5**로 멈춘다.
4. 다음 요청으로 일부만 바꾸거나 **Ctrl + Z**로 전체 변경을 한 번에 되돌린다. 장면 소품을 고치려면 해당 소품을 먼저 선택한다.

> 흰색과 청록색 로봇을 만들어 플레이어로 써 줘. 금빛 날개 가드와 남색 손잡이가 있는 1.1m 수정검을 만들어 오른손에 장착하고 묵직하게 휘두르도록 해 줘. 좌클릭하면 청록색 검격을 보여 주고 적을 맞히면 금빛 파편을 터뜨려 줘. (-2, -1.6, 0)에 같은 테마의 보물상자도 놓아 줘.

> 검의 보석과 검격만 보라색 #9C49FF로 바꾸고 검격 원호는 190도로 해 줘. 나머지는 유지해 줘.

기존 설계에 없는 사물도 직접 조립할 수 있다. 예를 들어 “(0.8, -1.6, 1.3)에 청록색 렌즈와 금색 쌍날개가 있는 0.9m 정찰 드론을 조립해 줘”라고 요청한다. 드론은 지정한 높이에 놓이는 장식물이다. 한 번에 소품 4개까지 요청할 수 있고, 같은 설계를 여러 위치에 놓으면 한 번 만든 모델을 공유한다.

## 제작 방법을 고르는 기준

| 필요한 결과 | 기본 도구 | 다른 경로를 선택할 때 |
|---|---|---|
| 정형 무기, 보물상자, 포션, 수정, 기둥 | [Blender 설계 9종](creative-model.md) | 새로운 기계, 탈것, 장식물은 AI가 배치한 최대 32개 부품과 좌우 대칭으로 조립 |
| 움직이는 플레이어 | [Atlas와 손발 IK](creative-motion.md) | 복잡한 실루엣은 Pixal3D 4면 생성과 조립·리깅을 거치며 자동 검수에서 보류될 수 있음 |
| 공격·대기·걷기·달리기·공중 자세 | 직접 작성한 곡선과 관절별 수정 | 특정 동작을 따라 하려면 로컬 MP4 또는 추출된 동작을 한 슬롯에 적용 |
| 검격·파편·번개·오라·불꽃 | [AetherFX 그래프 5종](creative-fx.md) | 새로운 연출은 별도 ChatGPT와 AetherFX 도구로 맞춤 그래프 제작 |
| 입력과 전투 | 기존 `gameplay_update`를 보존하거나 새 Luau 작성 | 공용 근접 판정 규칙, 모듈 설정, 프리팹은 각각 기존 편집 명령 사용 |

예시 검은 Blender에서 2.77초, 원화부터 거친 Pixal3D에서 214.50초가 걸렸다. 직접 설계한 검격은 프레임·방향 검수 포함 0.87초, 기존 예제 조정은 0.73초였지만 요청한 원호가 빠졌다. 같은 요청으로 맞춤 연출을 만든 한 번의 실행은 116.47초였다. 제작기마다 입력과 검수 범위가 다르며 이 수치에는 엔진 빌드가 포함되지 않는다. 세부 조건은 각 제작 문서를 참고한다.

## 설치와 데이터 사용

- [개발 환경](../README.md)과 Node.js 24 이상, ChatGPT로 로그인한 Codex CLI가 필요하다. AI 어시스턴트는 요청 해석에 계정 사용량을 쓴다. 직접 구조화한 MCP 요청으로 로컬 도구만 쓸 때는 모델 호출이 없다.
- [기존 MachAI Python 환경](../tools/character/README.md), Blender 5.x, 릴리스 에디터 옆의 `assetcook.exe`와 `MachGameplayCheck.exe`를 사용한다. Blender는 숨김 모드에서 실행한다. [AetherFX](../tools/vfx/install.md)는 이펙트 제작과 해당 효과를 포함하는 Player에 필요하다.
- **원화·맞춤 효과에 추가 ChatGPT 사용**은 프로젝트를 열 때 꺼져 있다. 이 설정과 명령의 허용 값이 모두 켜져 있어야 Pixal3D나 맞춤 이펙트를 실행한다. 원화, 4면도, 겹친 4면도를 한 번 수정하는 데 모델당 최대 3회의 이미지 요청이 발생할 수 있다. 맞춤 이펙트는 별도 제작 세션을 사용한다. 준비된 로컬 Pixal3D 모델이 필요하며 GPU 모델링은 기존 작업과 같은 잠금을 사용한다.
- 동작 자료는 프로젝트의 `assets/motions`에 둔다. 짧은 `.mp4`(최대 32 MiB, 15초) 또는 `.pose.json`(최대 4 MiB)을 넣고 새로고침한다. 총 128 MiB 안에서 최대 32개를 목록에 올린다. “포즈.mp4를 지금 캐릭터의 대기 동작에 적용해 줘”처럼 요청한다. 영상 변환에는 [MachMotionLab의 로컬 CPU 환경](creative-motion.md)이 별도로 필요하다. 원본 영상은 로컬에 두고 이름, 종류와 해시를 명령 문맥에 제공한다.
- `compose`의 실행 입력은 수치, 정해진 종류, 설명, 등록된 ID와 해시로 제한한다. 임의 실행 파일, Python 코드, URL과 업로드 경로를 지정할 수 없다. 모델의 작업 지시와 제작법을 프로젝트에 저장하므로 개인정보나 비밀을 프롬프트에 넣지 않는다.

## MCP 및 로컬 자동화

[연결 방법](../tools/studio-agent/README.md)에 따라 `studio_state`를 먼저 읽는다. `tools/list`가 현재 입력 스키마를 제공한다. 예를 들어 아래 함수는 로컬에서 로봇과 검을 만들고, 공격이 시작될 때마다 검격을 재생한다. `gameplay`를 유지할 때는 `source`에 `null`을 사용한다.

```js
function makeRequest(state) {
  const player = state.scene.entities.find(e =>
    e.components.character_motor && e.id !== state.settings.arena.enemy)
  return {
    expected_revision: state.revision,
    expected_context: state.context,
    command: {
      op: "compose", request_id: crypto.randomUUID(), entity: player.id,
      expected_sha256: state.gameplay.sha256, allow_art: false, source: null,
      avatar: { method: "atlas", primary: "#ECF2FF", secondary: "#18CFBA", accent: "#0A2853" },
      weapon: { method: "blender", category: "weapon", shape: "sword",
        prompt: "청록 수정검", size: 1.1, detail: "ornate", seed: 42,
        primary: "#18CFBA", secondary: "#EEC161", accent: "#0A2853" },
      motion: null, props: [],
      effects: [{ trigger: "attack_started", style: "slash", color: "#18CFBA",
        accent: "#CBF9FF", duration: 0.5, arc: 158, tilt: 24, intensity: 1,
        scale: 1, density: 1, loop: false, seed: 26041, prompt: null, offset: null }]
    }
  }
}
```

1. 위 결과를 `studio_compose`의 인자로 한 번 보낸다. `null`은 슬롯 유지, 빈 배열은 해당 영역의 변경 없음을 뜻한다. 새 Atlas는 자동으로 기본 동작을 만든다. 소품은 한 번에 4개, 효과는 발동 조건마다 한 개씩 총 5개까지 지정할 수 있다.
2. `accepted`를 받으면 `studio_job`에 `{id: reply.job}`을 보내 `running`과 `cancelling`을 벗어날 때까지 조회한다. `succeeded`에서 `production.steps`, `production.props`, `verification`을 확인한다. 취소는 새 상태의 버전과 함께 `studio_action`에 `{op:"cancel_job",id:reply.job}`을 보낸다.
3. 연결이 끊겼을 때 같은 세션에서는 같은 요청 ID와 같은 내용을 재전송할 수 있다. 이전 ID로 다른 제작을 시작할 수 없다. 다시 열었다면 기록을 확인하고 새 작업에만 새 ID를 사용한다. 재시도는 추가 계정 사용량을 쓸 수 있다.

## 검증과 복구

제작 요청은 플레이어 ID, 현재 상태, Luau 해시, 등록된 에셋을 확인한다. 새 플레이어 코드는 별도 프로세스에서 타입과 입력 샘플을 검사한다. 완성한 에셋을 임시 편집본에 연결하고 실제 Windows Player를 실행해 DX12로 장면을 검증한다. 동작, 발동 조건 또는 스크립트가 바뀌면 180틱, 그 외에는 2틱을 확인한다. 이 검증만으로 각 입력의 동작이나 예술적 품질까지 보장할 수는 없다.

실패하거나 반영 전 취소하면 기존 장면·스크립트와 사용 중인 에셋 연결을 유지한다. 이미 등록한 새 파일, 작업 폴더, 중복 방지 기록은 남을 수 있다. 에셋 변경이 감지되면 에디터에서 원본을 확인하고 다시 가져온다. 생성 원본과 로그는 `out/creative-jobs/<production.artifacts>`에서 확인한다. [프로젝트 전체 백업](../apps/studio/PROJECT_PERSISTENCE.md)을 권장한다.

이 기능은 액션 프로젝트의 플레이어와 무기, 장면 모델, 지정된 효과 이벤트, 플레이어 Luau를 다룬다. 소품 배치만으로 충돌체, 아이템 획득이나 문 열기 같은 규칙이 추가되지는 않는다. 점프 클립은 공중 상태에 연결하며 점프 입력을 새로 만들지 않는다. 기존 캐릭터의 동작 편집에는 지원하는 16관절 구조가 필요하다. 맞춤 이펙트의 시각적 일치와 영상 기반 깊이·발 접지는 플레이로 다시 확인한다.

### 개발자 검증

```powershell
$env:MAHA_BIN = (Resolve-Path 'out/build/windows-build-test/Release').Path
$env:BLENDER = 'C:/Program Files/Blender Foundation/Blender 5.3/blender.exe'
$env:MACH_TEST_BLENDER = '1'
$env:MAHA_MOTION_LAB = "$HOME/Desktop/MachMotionLab"
& "$HOME/MachAI/.venv/Scripts/python.exe" -m unittest tools.creative.test_plan tools.creative.test_model tools.creative.test_motion tools.creative.test_video tools.creative.test_fx
npm.cmd --prefix tools/studio-agent run check
npm.cmd --prefix tools/studio-agent test
npm.cmd --prefix tools/studio-agent run test:creative
```

마지막 명령은 별도 프로젝트와 숨김 MachStudio를 열고 실제 MCP, Blender, AetherFX 및 DX12 Player로 제작·오류·취소·실행 취소·다시 실행과 공격 입력을 검사한다. 외부 이미지 생성은 호출하지 않는다. 로컬 도구가 없으면 일부 Python 검사가 생략되므로 실제 실행 수를 확인한다.
