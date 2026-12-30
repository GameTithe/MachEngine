# 프로젝트 기획과 저장한 게임 비교하기

MachStudio에서 프로젝트에 연결한 폴더의 Markdown 기획서를 읽습니다. 결과는 게임별 `MachStudio/05 개발/기획 대조.md`에 기록합니다. 확인하려는 게임의 **프로젝트 지도 → 기획 대조**를 열면 기획서 이름, 원본 줄 번호, 저장값과 판정 근거를 함께 볼 수 있습니다. 기획서 원문과 체크 표시는 개발자가 관리합니다.

## 기존 기획서에 수용 조건 넣기

일반 Markdown 체크리스트는 그대로 사용할 수 있습니다. 한 줄에 한 필드와 값만 쓰면 아래 표에 있는 조건은 자동으로 비교합니다. 설명 문장, 단위가 다른 수치, 범위나 부등식은 직접 확인할 항목으로 남겨 둡니다.

| 항목 | 예시 |
| --- | --- |
| 이동 속도와 카메라 거리 | `- [ ] 이동 속도 5 m/s`, `- [ ] 카메라 거리 4 m` |
| 전투 | `- [ ] 공격력 17`, `- [ ] 플레이어 체력 100`, `- [ ] 적 체력 30` |
| 카메라 | `- [ ] 카메라 3인칭`, `- [ ] 카메라 1인칭`, `- [ ] 카메라 탑다운` |
| 렌더링 | `- [ ] 렌더링 툰`, `- [ ] 렌더링 PBR` |

자유로운 문장이나 다른 조건에는 같은 줄 끝에 짧은 HTML 주석을 붙입니다. 예를 들어 체력이 30인 적이 있어야 하면 `enemy.health`와 숫자 30을 비교합니다. 주석은 Obsidian 읽기 화면에 표시되지 않습니다. 명시한 주석이 한글 필드보다 우선합니다.

```markdown
# 전투

- [ ] 적의 초기 체력은 30이다. <!-- mach:enemy.health = 30 -->
- [ ] 이동 속도는 초당 5m다. <!-- mach:settings.movement_speed = 5 -->
- [ ] 3인칭 카메라를 사용한다. <!-- mach:bindings.camera.primary = "maha.camera.third_person" -->
- [ ] 플레이어가 무기를 장착하고 있다. <!-- mach:player.has_weapon = true -->
- [ ] 검격 신호에 이펙트를 연결한다. <!-- mach:effect = "player_slash" -->
- [ ] 결투장에 보물상자를 배치한다. <!-- mach:entity = "보물상자" -->
- [ ] 공격할 때 무게감이 느껴진다.
- [ ] 엔진에 공용 날씨 기능을 추가한다. <!-- mach:engine -->
```

조건은 한 항목에 하나입니다. 기대값은 JSON 숫자, 큰따옴표로 감싼 문자열 또는 `true`, `false`를 사용합니다. 문자열은 대소문자와 공백까지 일치해야 합니다. 식이나 코드는 실행하지 않습니다. 기본 Markdown 목록 기호, 번호 매긴 목록과 들여쓴 체크리스트를 읽으며 맨 앞의 YAML 속성, 코드 울타리, HTML 주석과 Obsidian `%%` 주석 안의 예시는 건너뜁니다.

## 판정 읽기

| 판정 | MCP 상태 | 판단하는 근거 |
| --- | --- | --- |
| 일치 | `match` | 저장값이 기획과 같거나 지정한 객체, 모듈, 이펙트 연결, 에셋 등록을 찾음 |
| 미구현 | `missing` | 명시한 존재 조건에 맞는 항목을 찾지 못함 |
| 불일치 | `mismatch` | 저장된 값과 기대값의 자료형은 같고 값은 다름 |
| 확인 필요 | `review` | 해석할 수 있는 조건이나 적용값이 없거나 비활성인 설정. 자료형이 다르거나 간접 의존성을 확인할 잠금 파일이 없는 경우도 포함 |
| 엔진 기능 요청 | `engine` | `<!-- mach:engine -->`을 명시한 항목. 게임의 **엔진 기능 요청** 노트에서 모아서 확인 |

체크한 항목도 같은 기준으로 비교합니다. 일치한 항목 수는 구현 진행률이 아닙니다. 예컨대 `player_slash`는 활성 이펙트의 발동 조건이며 실제 공격 입력이 그 신호를 보냈는지는 플레이로 확인해야 합니다. **검증 기록**에서 해당 리비전의 실행 근거를 따로 확인하세요.

## 사용할 수 있는 대조 키

게임이 바뀔 때 시스템 노트의 **대조 키** 열에 현재 저장된 항목이 표시됩니다. 파일에서 생략된 설정 중 편집기와 CLI가 저장본의 활성 모듈에서 확인한 값은 **모듈 적용값**으로 표시합니다. 모듈이 제공하지 않은 값은 추정하지 않습니다.

| 노트 | 대표 키 | 저장 근거 |
| --- | --- | --- |
| 모듈과 입력 | `engine.version`, `engine.engine_api`, `preset.id`, `bindings.render.style`, `bindings.camera.primary`, `bindings.aim.player` | `engine.maha.json`, `project.maha.json`의 프리셋과 역할 연결 |
| 모듈과 입력 | `settings.movement_speed`, `settings.simulation_hz`, `settings.module_settings.camera_distance`, `settings.module_settings.movement_mode` | 저장된 프로젝트 설정과 모듈별 재정의 값 |
| 플레이어와 전투 | `player.health`, `enemy.health`, `player.has_weapon`, `settings.combat.rules.damage` | 캐릭터 모터, 적 ID, 액터 초기값과 장비 객체 연결 |
| 플레이어와 전투 | `combat.gameplay`, `combat.script` | 두 값은 각각 플레이어와 공통 전투 Luau를 프로젝트에서 재정의했는지 나타냄. 기본 규칙을 따르는 경우 false |
| 장면과 프리팹 | `scene.entities`, `scene.collider`, `scene.mesh_renderer`, `scene.character_motor`, `prefab.sources`, `prefab.instances` | 현재 장면의 객체 수, 구성 요소를 가진 객체 수와 프리팹 원본 및 사본 수 |
| 모델과 연출 | `animation.motion_set`, `animation.hand_joint`, `effects.enabled`, `assets.registered` | 전투 애니메이션 연결과 활성 효과 수, 에셋 등록 수 |
| 모델과 연출 | `avatar.method`, `weapon.method`, `weapon.shape`, `weapon.size`, `animation.style` | 장착한 모델과 에셋 ID가 일치하는 제작 설정 |

다음 네 키는 항목의 존재 여부를 확인합니다.

| 조건 예시 | 확인하는 항목 |
| --- | --- |
| `entity = "보물상자"` | 현재 장면에 저장한 객체 이름 또는 전체 UUID. 이름이 없는 기본 객체는 **장면과 프리팹**에 표시된 UUID를 사용 |
| `module = "maha.animation"` | 직접 선택한 모듈 또는 `modules.lock.json`에 기록된 의존 모듈 |
| `effect = "player_hit"` | 활성 발동 조건. `startup`, `player_attack_started`, `player_slash`, `player_hit`, `player_death` 등을 사용 |
| `asset = "74000000-0000-4000-8000-000000000001"` | `.maha/assets/records`에 등록한 에셋 UUID. 원본이나 캐시의 정상 재생은 별도 검사 |

## 저장·복구와 표시 한도

- 편집 중인 초안은 저장 후 반영합니다. 현재 장면은 `primitive.scene.json`과 `settings.scene_snapshot`이 가리키는 파일의 해시로 확인합니다. 편집본이 있으면 실제 편집본을 읽습니다.
- `.maha/revision.json`이 없는 새 프로젝트나 다른 PC에서 복제한 프로젝트는 리비전 0에서 시작합니다. `.maha/pending.json`이 남아 있으면 먼저 프로젝트를 다시 열어 저장 복구를 확인하세요. 저장 도중 파일이 바뀌면 동기화를 다시 시도해야 합니다.
- 기획 대조는 프로젝트당 앞 1,000개 체크리스트 항목을 집계합니다. 한도를 넘으면 일부만 집계했다고 표시합니다. 긴 표는 노트에서 일부 행을 생략합니다. MCP `wiki_audit`의 `offset`과 `limit`으로 집계된 나머지 항목을 조회할 수 있습니다.
- 시스템 노트에는 에셋 등록 정보, 설정과 코드 해시를 기록합니다. Luau 본문과 원화 프롬프트는 여기에 복사하지 않습니다.
- 한 번에 읽는 프로젝트 기록 합계는 96 MiB까지입니다. 개별 한도는 프로젝트 8 MiB, 장면 파일당 16 MiB, 모듈 잠금 2 MiB, 리비전 이력 64 MiB입니다. 장면 객체 16,384개, 등록 에셋 4,096개를 넘으면 대조를 중단합니다. 읽을 수 없는 자료 때문에 미구현으로 잘못 판정하지 않도록 오류가 난 자료는 먼저 복구하세요.

## 개발자 확인

저장소에서 `node --test tools/studio-agent/wiki-evidence.test.ts`를 실행합니다. [저장 상태 수집](../tools/studio-agent/wiki/evidence.ts), [기획 대조](../tools/studio-agent/wiki/evidence-audit.ts), [시스템 노트와 변경 요약](../tools/studio-agent/wiki/evidence-notes.ts)은 로컬 파일만 읽는 경로로 검증할 수 있습니다.
