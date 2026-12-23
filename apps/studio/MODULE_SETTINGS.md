# 모듈이 제공하는 프로젝트 설정

MachStudio는 시작할 때 설치된 `modules/*/module.json`을 읽는다. 프로젝트에서 활성화한 모듈의 `editor.fields`로 새 프로젝트와 프로젝트 설정 화면을 만든다. 실행 가능한 액션 프리셋과 모듈 구성이 일치해야 한다.

## 아레나에서 바꿀 수 있는 값

| 항목 | 새 프로젝트의 기본값 | 적용 방식 |
| --- | --- | --- |
| 렌더 형식과 카메라 형식 | 툰, 3인칭 | 툰·PBR과 1인칭·3인칭·탑다운을 독립적으로 조합한다. |
| `camera_distance` | 4 m | 3인칭에서 1~12 m로 설정한다. 벽이 가까우면 충돌을 피하도록 실제 거리가 줄어든다. |
| `rotation_speed` | 1배 | 1·3인칭 마우스 감도를 0.1~5배로 조절한다. 탑다운에서는 비활성화된다. |
| `movement_mode` | `wasd` | `arrows`로 바꾸면 방향키로 이동한다. |
| `aim_mode` | `auto` | 1·3인칭은 화면 중앙, 탑다운은 커서를 따른다. `movement`는 이동 중에 진행 방향을 우선하고 멈추면 기본 조준으로 돌아간다. |
| `movement_speed` | 5 m/s | 0.01~32 m/s 범위다. 이 항목이 없는 구형 프로젝트는 기존 동작인 1 m/s로 연다. |
| `combat_enabled`, `damage` | 켜짐, 10 | 끄면 양쪽의 진행 중인 공격이 취소되고 공격력 입력이 잠긴다. 공격력은 1~10000의 정수다. |
| `interaction_enabled` | 꺼짐 | 켜면 `maha.interaction.switch`를 프로젝트에 추가한다. E 키를 한 번 누를 때마다 4 m 안의 첫 번째 구조물 표면 색상이 바뀐다. 장애물을 통과하지 않는다. |
| `navigation_enabled` | 켜짐 | 끄면 적이 추적 이동을 멈춘다. 전투가 켜져 있으면 사거리 안에서는 여전히 공격한다. |

아레나의 적과 라운드 규칙은 전투와 경로 탐색 서비스에 의존한다. 이 두 스위치는 해당 동작만 제어한다. 상호작용 스위치는 실제 프로젝트의 모듈 목록을 변경한다. 켜진 구조물이 있으면 플레이 중 제거가 거부된다. [저장과 교체 규칙](PLAY_MODE.md)을 참고한다.

## 조작과 카메라 연결

새 프로젝트와 **프로젝트 설정**(`Ctrl+,`)에서 **조작 모듈 선택**을 연다. 현재 렌더 형식과 규칙을 유지할 수 있는 조합만 표시한다. 조작 방식이나 기본 조준을 선택하면 함께 바뀌는 카메라, 조준, 조작과 캐릭터 머리 표시를 확인할 수 있다. 화면 중앙 조준은 1인칭과 3인칭에 모두 있으므로 목록에서 사용할 시점을 함께 고른다. 이동 역할은 현재 캐릭터 모터 한 종류만 제공한다.

**선택 적용**은 연결을 한 번에 변경한다. 편집 중에는 `Ctrl+Z`로 한꺼번에 되돌릴 수 있다. 플레이 중에는 변경한 조합으로 상태 복원에 성공해야 실제 게임이 바뀐다. 취소하거나 창을 닫으면 이전 조합을 유지한다.

**현재 연결**에서 역할별로 실제 연결된 모듈을 확인한다. 설치 목록의 번호는 프로젝트에 선택한 모듈의 활성화 순서다. **DX12 실행 중**은 현재 Player의 하드웨어 프레임을 뜻한다. **DX12 실행 확인**은 같은 빌드와 프로젝트의 [저장된 실행 증거](PLAY_MODE.md#실행-확인)를 뜻한다. 개별 모듈의 모든 기능을 검사했다는 의미는 아니다.

## 설정 항목 추가

다음은 [3인칭 카메라](../../modules/maha.camera.third_person/module.json)의 설정을 선언하는 예다. 기존 모듈에 항목을 추가하려면 해당 모듈의 `editor.fields`를 수정하고 MachStudio를 다시 시작한다.

```json
{
  "editor": {
    "name": "3인칭",
    "role": "camera.primary",
    "order": 20,
    "fields": {
      "camera_distance": {
        "label": "카메라 거리",
        "group": "카메라",
        "type": "number",
        "order": 10,
        "default": 4,
        "min": 1,
        "max": 12,
        "step": 0.05,
        "unit": "m",
        "description": "캐릭터 뒤의 목표 거리입니다."
      }
    }
  }
}
```

- 키는 설치한 모듈 사이에서 고유해야 한다. `group`이 새 이름이면 에디터가 접을 수 있는 섹션을 추가하고, 같은 그룹 안에서는 `order`와 키 순서로 정렬한다. `role`은 카메라나 렌더 제공자를 선택할 때 사용한다.
- `number`와 `integer`에는 최솟값·최댓값과 드래그 속도 `step`이 필요하다. `enum`의 `options`에는 고유한 문자열 `value`와 표시할 `label`을 넣는다. `boolean`은 체크박스다. `module`은 선택 설치된 네이티브 모듈을 프로젝트에 추가하거나 제거하는 체크박스로, 모듈당 한 개만 선언하고 기본값은 `false`다.
- 같은 모듈의 독립적인 불리언이 켜져야 하면 `enabled_if`에 그 키를 넣는다. 특정 모듈 중 하나가 활성화되어야 하면 `requires_any`에 모듈 ID 목록을 넣는다. 두 조건을 함께 쓰면 모두 충족해야 한다. 조건에는 `disabled_reason`을 붙인다. 실제 설치 버전과 충돌, 전이 의존성은 모듈 해석기가 검사한다.
- 설정 선언은 화면 구성, 검증, 저장과 실행 요청 전달에 쓰인다. 새 동작은 해당 모듈이나 Player에서 값을 읽어 구현한다. 새로운 카메라 전략이나 네이티브 모듈은 제공 계약과 빌드 연결도 필요하다.

## 상태 확인과 변경

`maha project inspect --project <폴더> --json`의 `result.parameters`와 Studio 상태의 `parameters`에서 소유 모듈, 현재 값, 기본값, 허용 범위, 선택지, 활성 여부와 이유를 읽는다. Studio는 저장 전 편집값을, CLI는 디스크에 저장한 값을 보여 준다.

```powershell
& $maha profile plan --project $game --set movement_mode=arrows --output-plan out/controls.plan.json
& $maha change apply --project $game --plan out/controls.plan.json --request-id ([guid]::NewGuid().ToString())
```

Studio의 `profile` 명령은 한 번에 여러 값을 반영할 수 있다. 아래는 현재 리비전과 편집 문맥을 검사하는 `action` 요청 안의 `command` 예다.

```json
{"op":"profile","fields":{"rotation_speed":1.25,"movement_mode":"arrows","combat_enabled":false}}
```

검증에 실패한 요청은 편집 상태를 변경하지 않는다. 시점을 바꾸면 이전 카메라의 설정은 보관하고 현재 시점에서 쓸 수 있는 값만 Player에 보낸다. 새 설정은 기본값과 다른 값만 `settings.module_settings`에 쓴다. 기존 이동 속도와 공격력은 각각 `settings.movement_speed`와 `settings.combat.rules.damage`에 유지한다. 모듈 선택은 프로젝트의 `modules`에 기록한다.
