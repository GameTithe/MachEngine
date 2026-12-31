# MachStudio의 AI 연결

Node.js 24에서 실행한다. 실행 중인 Windows MachStudio의 세션 ID를 `--pipe` 또는 `MAHA_STUDIO_PIPE`로 지정한다. 영어 대소문자, 숫자와 하이픈만 허용한다. 실행 시 별도 npm 패키지가 필요하지 않다.

## 상태 확인과 명령

저장소 루트에서 PowerShell로 실행한다. 예시의 `12345`를 편집기에 표시된 세션 ID로 바꾼다.

```powershell
$env:MAHA_STUDIO_PIPE = '12345'
$OutputEncoding = [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$cli = 'tools/studio-agent/cli.ts'
node $cli commands
$state = (node $cli state | ConvertFrom-Json).result
@{
    expected_revision = $state.revision
    expected_context = $state.context
    command = @{ op = 'panel'; panel = 'inspector'; visible = $true }
} | ConvertTo-Json -Compress | node $cli action
```

편집 명령에는 프로젝트 revision과 해당 세션의 선택·도구·초안 등이 반영된 context가 모두 필요하다. 장면과 프로필 편집은 메모리 초안을 바꾼다. `save`로 저장하며 `play`도 저장 후 시작한다. `refresh`는 수정하지 않은 프로젝트에서 사용한다. 보낸 뒤 연결이 끊기면 실행 여부가 불확실하므로 새 `state`를 확인한다. `accepted` 응답에 `job`이 있으면 `state.job`에서, `asset_request`가 있으면 `state.asset_studio.library.request`와 `asset_library`에서 진행 상황을 확인한다.

`state`, `commands`, `asset_library`, `screenshot`은 모델을 호출하지 않는다. `action`으로 생성 작업 실행, 스타일 시안 생성, 시각 검증을 요청하면 로그인된 ChatGPT 계정의 사용량을 소모하며 프롬프트·참조 이미지 또는 검사 이미지가 전송될 수 있다. `screenshot`은 `result.mimeType`과 `result.data`에 PNG와 base64 데이터를 반환한다. 저장 경로를 받지 않는다. 각 명령은 로컬 Windows 파이프에 UTF-8 JSON 한 줄을 보내고 응답 한 줄을 읽는다. 요청은 64 KiB, 응답은 32 MiB까지 처리한다. 실패는 종료 코드 1과 `{"ok":false,"error":{"code":"...","message":"..."}}`로 돌려준다.

재생 중이거나 일시 정지한 게임에서 `quick_save`로 현재 진행 상태를 저장하고 `quick_load`로 불러온다. 경로와 슬롯 인자는 받지 않는다. `state.runtime.save`에 작업 단계, 진행 여부, 형식과 저장 시점의 틱, 마이그레이션 및 백업 사용 여부, 오류가 표시된다. 슬롯 작업 중에는 다음 요청을 보내기 전에 `busy`가 해제되고 `phase`가 바뀌었는지 확인한다. 장면과 프로필은 `save`로 저장한다.

## 자연어 질문과 편집

`ask`는 개발자 PC의 Codex CLI와 ChatGPT 로그인을 사용하며 실제 모델 사용량이 발생한다. `MAHA_CODEX_MODEL`과 `MAHA_CODEX_EXECUTABLE` 설정은 기존 `tools/agent`와 공유한다.

```powershell
'지금 어떤 객체가 선택돼 있고 어떤 도구가 켜져 있어?' | node $cli ask
'첨부한 이미지에서 가장 밝은 색을 선택한 상자에 적용해 줘' | node $cli ask --image (Resolve-Path .\reference.png).Path
$state = (node $cli state | ConvertFrom-Json).result
'선택한 상자를 빨간색으로 바꿔 줘' | node $cli ask --revision $state.revision --context $state.context
```

한 번에 한 가지 편집 또는 질문을 요청한다. 요청문은 표준 입력으로 받는다. 버전 인자를 둘 다 주면 모델을 호출하기 전에도 현재 상태와 비교한다. 모델에는 질문과 장면·패널·컨트롤·모듈·진단 등 선택한 상태 항목을 전송한다. 프로젝트에 민감한 내용이 있는지 먼저 확인한다. 화면을 자동으로 캡처하거나 파이프 ID를 전송하지 않는다. 입력은 최대 4,096자, 모델에 보내는 상태는 256 KiB까지다.

AI 어시스턴트 입력창에서 Ctrl+V로 이미지를 붙여넣고 요청을 보내면 Codex가 첨부 이미지를 참고한다. CLI에서는 `ask --image`에 로컬 PNG 파일 하나의 절대 경로를 지정한다(최대 32 MiB). 첨부한 이미지 자체가 모델에 전송되므로 민감한 내용이 없는지 확인한다. Codex에는 임시 폴더의 `reference.png` 사본을 전달하고 요청이 끝나면 사본을 정리한다.

질문은 `answered`와 `answer`를 반환한다. 명령은 구조와 대상 ID를 검사하고 첫 조회의 버전으로 편집기에 보낸다. 기존 장면 객체를 수정하는 자연어 요청은 선택된 한 객체에만 적용할 수 있다. 사용량은 `result.provider.usage`로 확인한다. 모델 호출 뒤 실패한 경우 확인된 사용량은 `provider`에 남긴다.

## 네이티브 게임 설정

`state.native_game`이 있으면 `settings.project_sections['studio.game'].data`에서 이 게임의 설정 목록(`fields`), 현재 값(`values`), 장면 역할과 엔티티 ID(`roles`)를 확인한다. 예를 들어 경기 시간을 초 단위로 공개한 게임에서는 “경기 시간을 45초로 바꿔 줘”라고 요청하거나 다음 명령으로 같은 초안을 만들 수 있다.

```powershell
$state = (node $cli state | ConvertFrom-Json).result
$state.settings.project_sections.'studio.game'.data.fields
@{
    expected_revision = $state.revision
    expected_context = $state.context
    command = @{ op = 'game_setting'; key = 'round_seconds'; value = 45 }
} | ConvertTo-Json -Compress | node $cli action
```

게임을 멈춘 상태에서 한 번에 한 항목을 수정한다. `undo`와 `redo`도 새로 조회한 revision과 context를 사용한다. 정수와 실수는 각 필드의 최솟값과 최댓값을 포함한다. 선택 항목은 0부터 시작하는 번호, 스위치는 불리언, 색은 RGB 정수다. 자연어 요청에서는 “HUD 강조색을 #32D4AB로 바꿔 줘”처럼 색을 지정할 수 있다. 오브젝트 위치와 색은 선택한 뒤 `scene` 명령으로 편집한다.

배치한 모델을 교체할 때는 `scene` 명령의 `field`를 `asset_id`로 지정하고 `entity`에 오브젝트 UUID, `value`에 `state.assets`에서 `stale=false`인 모델의 UUID를 넣는다. 내장 도형과 파일 경로는 사용할 수 없다. 교체한 모델은 원래 캐릭터의 관절 애니메이션을 공유하지 않을 수 있다.

네이티브 게임의 `ask`에는 게임 코드 본문을 보내지 않는다. `luau` 필드는 편집기나 직접 호출한 CLI·MCP `game_setting`에서 전체 소스(UTF-8 1~8,192바이트, NUL 제외)로 수정한다. 초안 반영과 저장 시 검증을 구분한다. 신뢰 권한은 사용자가 편집기에서 허용한다. 내보내기는 허용한 게임의 변경 사항을 저장한 뒤 편집기나 로컬 CLI `action`에서 `{"op":"export_game"}`을 명시한다. `ask`와 MCP는 신뢰 승인과 내보내기를 지원하지 않는다.

## AI 에셋 스튜디오

네이티브 패널 ID는 `character`다. `state.asset_studio`에서 현재 탭, 선택 모델과 버전, 생성 입력, 검사 상태, 미리보기와 요청 상태를 읽는다. 최초 등록 모델 검색은 패널을 열거나 `asset_studio.sync`를 실행할 때 시작한다. 파일 목록은 `asset_library`로 따로 읽는다.

```powershell
$state = (node $cli state | ConvertFrom-Json).result
@{
    expected_revision = $state.revision
    expected_context = $state.context
    command = @{ op = 'asset_studio'; action = 'navigate'; tab = 'library'; expanded = $true }
} | ConvertTo-Json -Compress | node $cli action
'{"category":"prop","limit":10,"offset":0}' | node $cli asset_library
```

| 작업 | `asset_studio`의 `action` |
| --- | --- |
| 라이브러리 | `sync`, `edit`, `activate`, `validate` |
| 화면 | `navigate`로 탭·검색·선택·상세 화면 설정. `detail: "art"`는 생성 이미지, `art_image`는 해당 에셋 작업의 `artifacts[].image` 선택값이다. 빈 문자열로 최신 이미지를 따라간다. `ui.displayed_art`로 표시 중인 경로를 확인할 수 있다, `preview`의 `options`로 시점·모드·조명 변경 |
| 대기열 | `enqueue`, `run`, `pause`, `remove`, `retry` |
| 스타일 | `select_style`, `save_style`, `preview_style` |

- 버전의 `stale`이 참이면 배치할 수 없다. `reimport`가 참이면 장면 저장 후 `asset_reimport`에 기존 `asset_id`와 `expected_key`를 보낸다. 비동기 결과의 `job`이 끝난 뒤 `asset_library`에서 버전을 다시 읽는다. 확대 패널은 다른 편집을 차단하므로 이때는 `state.busy` 대신 해당 작업의 `status`로 완료를 판단한다.
- `asset_library`는 `asset`, `job`, `search`, `category`, `folder`, `favorites`, `offset`, `limit`을 받는다. 한 페이지에 최대 100개씩 에셋과 큐를 반환한다. 프로젝트 라이브러리 ID와 버전 ID는 32자리 문자열이고, 장면에 배치할 `asset_id`는 등록된 AssetDB UUID다.
- `enqueue`는 `items`에 카테고리와 프롬프트 또는 프로젝트 상대 이미지 경로, 시도 횟수 `count` 등을 지정한다. `start:false`로 넣으면 대기 상태로 저장한다. 실행 시에는 이미지 생성과 GPT 시각 검증에 ChatGPT 사용량이 발생한다. 외부 전송에 대한 사용자의 지시를 확인한 뒤 실행한다. 기존 GLB의 `validate`에 `visual:false`를 주면 로컬 검사만 수행한다. 검사는 버전을 추가하고 기본 버전을 유지한다. 사용자가 결과를 선택할 때 `activate`로 기본 버전을 바꾼다.
- 작업 접수(`request.status=accepted`) 직후 프로세스가 종료되면 `failed`와 함께 복구 상태가 표시된다. `pending=false`와 `running=false`를 확인한 뒤 `asset_library`에서 원래 작업 ID를 조회한다. `paused=true`로 복구된 대기열은 새 요청을 만들지 말고 `run`으로 재개한다. 정상 종료(`finished`)에서도 `result.failed`와 후보별 품질을 확인한다.
- 긴 작업은 요청을 접수한 뒤 추가 편집을 허용한다. `library.pending`은 요청 접수 중, `library.running`은 백그라운드 실행 중을 의미한다. `asset_request`는 요청 ID이며 개별 작업은 `request.result.jobs`로 얻는다. 목록 갱신과 작업 진행률은 장면의 `context`를 바꾸지 않는다. 실제 장면 또는 AssetDB 목록이 달라지면 기존 편집 명령의 `context`를 무효화한다.
- 에셋에 관한 결정은 `asset_library`가 반환한 `revision`을 `asset_studio` 명령에 함께 보낸다. 편집기는 명시된 값이 현재 목록과 다르면 `E_STALE_CONTEXT`를 반환한다. 변경 명령은 작업자가 파일 잠금 안에서 다시 검사한다. 특히 `edit`와 `run`에 값을 생략하면 명령 접수 당시 목록을 기준으로 검사하므로 이전에 읽은 목록을 보호하려면 해당 값을 명시한다. 사용자가 새 목록을 확인하기 전에 실패한 실행 명령을 반복하지 않는다.
- 장면 배치는 `{"op":"scene","field":"create_asset","value":{"asset_id":"<등록 UUID>","translation":[0,0,0]}}`을 사용한다. 장면 초안에서 실행 취소할 수 있다.

## 프리팹과 에셋

선택 객체의 프리팹 작업은 `{"op":"prefab","action":"create","entity":"<UUID>"}` 형식을 사용한다. `action`은 `create`, `instantiate`, `reapply`, `revert`, `detach` 중 하나다. 에셋은 `state.assets`에서 확인한 ID와 현재 키를 `{"op":"asset_reimport","asset_id":"<UUID>","expected_key":"<SHA-256>"}`에 담는다. 두 명령 모두 `expected_revision`, `expected_context`와 함께 전달한다. AI는 에셋 경로를 직접 지정할 수 없다.

기존 에셋을 옮겼거나 가져오기 설정을 바꿀 때는 엔진 CLI에서 프로젝트 상대 경로와 기존 ID를 지정한다.

```powershell
$db = (maha asset list --project .\MyProject --json | ConvertFrom-Json).result
$hero = $db.assets | Where-Object source -EQ 'assets/old-hero.glb'
maha asset reimport --project .\MyProject --id $hero.asset_id --source assets/hero.glb --variants assets/hero.variants.json --style toon --expected-key $hero.key --expected-revision $db.revision --json
```

처음 가져올 때는 `--source`만으로 ID를 발급받을 수 있다. `--id`로 다시 가져오면 생략한 설정은 이전 기록을 유지한다. `--clear-variants`는 기존 재질 설정 파일 연결을 해제한다. 이전 변환기가 설정 파일 경로를 기록하지 않았고 해시로 찾을 수 없으면 `--variants`로 지정한다. `asset list`에서 `stale`과 `reason`으로 원본·외부 텍스처·설정·변환기 변경을 확인한다. 대상 에셋만 다시 변환하므로 같은 외부 파일을 쓰는 다른 에셋은 별도로 가져온다.

## AI 모델과 플레이어 게임 로직

**AI 어시스턴트 → AI 모델**에서 이름이나 ID를 검색해 모델을 선택하고, **추론 강도**에서 별도로 단계를 정한다. 검색 결과가 없으면 유효한 모델 ID를 직접 선택할 수 있다. 모델의 기본값은 `MAHA_CODEX_MODEL` 또는 내장 모델을 사용한다. 추론의 기본값은 Codex에 맡긴다.

시작할 때 Codex 홈의 `models_cache.json`에서 표시 가능한 모델과 지원 단계를 읽는다. 목록이 비어 있으면 기본 후보를 표시한다. 실제 사용 가능 여부는 계정에 따라 다르다. 모델 변경 시 기존 추론 강도를 지원하면 유지하고, 지원하지 않으면 기본값으로 돌아간다. 설정은 이 PC의 `out/studio/assistant-model.txt` 첫째 줄과 둘째 줄에 저장한다. 예전 한 줄짜리 모델 설정도 읽는다.

터미널에서는 `node tools/studio-agent/cli.ts ask --model gpt-6.3-astra --effort medium`처럼 두 옵션을 함께 또는 각각 지정하고 표준 입력으로 요청을 보낸다. 이 설정은 에디터의 대화에만 적용된다.

플레이를 정지하고 변경 내용을 저장한 뒤 아래처럼 요청한다.

- “로봇을 만들고 오른손에 새 청록 수정검을 장착해 줘. 묵직한 공격 동작과 좌클릭 시 검격, 명중 시 금빛 파편을 넣어 줘.”
- “좌클릭할 때마다 검 베기 이펙트를 보여줘. 체력이 30 이하면 이동 속도를 1.5배로 바꿔줘.”
- “플레이어를 등록된 용사 모델로 바꾸고 오른손에 기본칼을 장착해. 좌클릭 시 베기 효과를 넣어줘.”

첫 요청은 [모델·동작·이펙트 제작](../../docs/creative.md)을 함께 실행한다. 세 번째 요청에는 해당 이름으로 식별할 수 있는 3D 에셋이 필요하다. 원화만 있는 경우 장착할 수 없다. **Player → 인스펙터 → 플레이어 장비**에서도 캐릭터와 오른손 모델을 선택할 수 있다. 무기는 자식 오브젝트로 배치되며 생성한 리그는 손잡이 위치와 크기를 직접 조정할 수 있다. 기존 장비만 바꾸는 장면 명령은 초안으로 남는다.

플레이어 로직은 **Luau → 플레이어 로직 보기**에서 확인한다. `action.*` 프로젝트에서 근접 전투와 Luau 모듈을 켜야 한다. `gameplay_update(frame: GameplayFrame): GameplayDecision`은 60Hz 틱마다 체력, 공격 대기 틱, 이동 축, 공격 누름·유지, 대시와 상호작용 입력을 받는다. 반환값은 이동 배율 `speed_scale`(0~2), `attack`, `dash`, 검격 효과 `slash`이다. 장면 파일이나 외부 API에 직접 접근하는 코드는 지원하지 않는다.

`studio_action`에서 코드와 장비를 함께 바꾸려면 기존 리비전과 컨텍스트 가드에 다음 명령을 넣는다.

```json
{"op":"gameplay","expected_sha256":"<state.gameplay.sha256>","source":"<전체 strict Luau 모듈>","loadout":{"entity":"<player UUID>","model":"<모델 UUID>","weapon":"<무기 UUID>"}}
```

`loadout`의 null은 장비 유지, 슬롯의 null은 해당 슬롯 유지, `source`의 null은 기본 코드 복원이다. 저장 위치는 `settings.combat.gameplay`다. `accepted`는 검증 시작을 의미한다. 작업의 최종 상태와 오류를 확인한다. 실제 Player의 180틱 검사에 실패하면 기존 코드와 장비를 보존하며, 성공하면 한 번에 저장한다. 실행 취소로 이전 버전을 복원할 수 있다. 검증에 포함되지 않은 입력과 시간대는 직접 플레이로 확인한다.

## Luau 근접 전투 규칙

`action.*` 프로젝트의 모든 전투 캐릭터는 자신의 체력과 공격 상태를 같은 `combat_update` 함수에 전달한다. 예를 들어 ‘체력이 30 이하인 캐릭터는 근접 공격을 시작하거나 타격할 수 없게 Luau 규칙을 바꿔 줘’라고 요청할 수 있다. 피해량만 바꿀 때는 `profile` 명령을 사용한다.

`ask`는 전투나 스크립트를 가리키는 표현이 있을 때 현재 규칙 원문, 편집 중인 스크립트와 타입 정보를 모델에 보낸다. 다른 요청에는 규칙의 출처와 함수 이름 등을 포함한 요약을 보낸다. 선택한 객체는 컴포넌트를 모두 유지하고 그 밖의 객체와 컨트롤, 이력은 요약한다. `state`와 MCP의 `studio_state`에는 전체 편집기 상태가 포함된다.

AI는 재생과 다른 작업이 멈추고 저장할 장면이나 프로필 및 미제출 스크립트 초안이 없을 때 규칙을 교체할 수 있다. 편집기는 수정한 규칙을 프로젝트의 `settings.combat.script`에 저장한다. 원본 모듈 파일은 그대로 둔다. 직접 명령을 보낼 때는 `expected_revision`과 `expected_context`에 더해 `{"op":"script","expected_sha256":"<state.script.sha256>","source":"<전체 Luau 모듈>"}`을 전달한다. 원본 규칙으로 되돌릴 때는 `source`를 `null`로 둔다. AI와 MCP에는 파일 경로를 전달할 수 없다.

엔진 CLI에서는 다음과 같이 기본 규칙을 바꾸고 후보를 적용할 수 있다. 새 `action.third_person.toon` 프로젝트를 만든 뒤 PowerShell 7에서 실행하는 예다.

```powershell
$project = '.\MyProject'
$scriptInfo = maha script inspect --project $project --json | ConvertFrom-Json
$gate = $scriptInfo.result.source.Replace('frame.health == 0', 'frame.health <= 30')
Set-Content .\gate.luau -Value $gate -Encoding utf8NoBOM -NoNewline
maha script plan --project $project --source .\gate.luau --expected-sha256 $scriptInfo.result.sha256 --output-plan .\gate.plan.json --json
if ($LASTEXITCODE -eq 0) {
    maha change apply --project $project --plan .\gate.plan.json --expected-revision $scriptInfo.project_revision --request-id ([guid]::NewGuid()) --json
}
```

`script plan`은 첫 줄의 `--!strict`, 최대 8,192바이트인 소스와 원본 해시를 확인해 후보를 만든다. `--source` 대신 `--reset`을 쓰면 기본 규칙으로 복귀하는 후보가 된다. `change apply`는 실제 Player에서 타입과 외부 모듈 접근, 실행 한도와 전투 판정을 검증한다. 180틱 중 실패가 발생하면 기존 프로젝트와 실행본은 유지된다. 성공한 작업은 `history undo`로 되돌릴 계획을 만든 뒤 `change apply`로 적용할 수 있다. 180틱 이후나 다른 입력에서의 동작은 추가 플레이 테스트가 필요하다.

## MCP

[MCP stdio](https://modelcontextprotocol.io/specification/2025-11-25/basic/transports)를 지원하는 클라이언트에서 `node`를 실행 파일로 지정하고 `<저장소 절대 경로>/tools/studio-agent/mcp.ts`, `--pipe`, `<세션 ID>`를 각각 인자로 전달한다.

| 도구 | 동작 |
| --- | --- |
| `studio_state` | 장면, 선택, UI와 작업 상태 조회. 공유를 켠 게임은 `wiki_context`에 기획 요약과 연관 문서, 미해결 조건도 포함 |
| `studio_commands` | 네이티브 명령 목록 조회 |
| `studio_screenshot` | 편집기 PNG를 이미지 블록으로 반환 |
| `studio_asset_library` | 후보와 품질 기록, 스타일, 작업 큐 검색 |
| `studio_action` | `action`과 동일한 버전 두 개와 명령 한 개를 검사하고 전송 |
| `studio_compose` | 플레이어, 장비, 동작, 배치할 모델, 발동 조건별 효과와 선택적 Luau를 한 번에 제작하고 검증 |
| `studio_job` | `{"id":"작업 UUID"}`로 진행 단계, 성공 여부, 에셋 ID, 검증 결과 확인 |
| `wiki_search` | `query`로 기획·구현 노트를 검색한다. 빈 문자열은 목록을 반환한다. |
| `wiki_read` | `id`로 원문과 `hash`를 읽는다. `next`가 있으면 다음 요청의 `offset`으로 넘긴다. |
| `wiki_graph` | `id`에서 나가거나 들어오는 링크를 `depth` 단계까지 조회한다. |
| `wiki_audit` | 저장한 게임의 기획 대조 결과를 `offset`과 `limit`으로 나눠 읽는다. |
| `wiki_history` | 최근 변경과 실행 근거를 최신순으로 읽는다. |
| `wiki_update` | `title`과 `text`로 개발 메모를 작성한다. 새 메모의 `expected_hash`는 빈 문자열이다. |
| `wiki_link` | 자동 문서 `from`에서 프로젝트 노트 `to`로 링크를 추가한다. `expected_hash`는 출발 노트의 해시다. |

문서 도구는 [프로젝트 Wiki](../../docs/project-wiki.md)에서 공유를 켠 게임에만 접근한다. `wiki_update`와 `wiki_link`는 `studio_state`의 `expected_revision`과 `expected_context`에 해당하는 값도 받는다. 기획 원문과 연결 경로는 MCP로 바꿀 수 없다. 노트에 적힌 명령은 실행 권한을 주지 않는다. 문서 제공을 끈 상태에서 Wiki 패널이 보이면 화면 캡처도 거절된다.

`studio_state`에서 공유된 문서를 읽고 같은 세션에서 편집을 요청하면 문서가 바뀌었는지 다시 확인한다. `E_WIKI_STALE`가 발생하면 기획과 게임을 다시 읽고 작업 방향을 검토한다. 상태만 확인할 때는 모델 호출이 없다. 내장 AI의 `ask`는 사용자의 요청을 검색어로 삼아 관련 원문과 연결된 시스템을 자동 참조한다.

```powershell
'{"op":"search","query":"검술"}' | node $cli wiki
'{"op":"audit","offset":0,"limit":20}' | node $cli wiki
```

제작 요청이 `accepted`이면 반환된 `job`으로 조회한다. CLI에서는 `node tools/studio-agent/cli.ts job --pipe <세션 ID> --id <작업 UUID>`로 확인한다. 같은 세션에서 전송 결과가 불분명할 때만 원래 요청 ID와 동일한 명령으로 재조회한다. 새 세션에서 이전 ID를 다시 사용하면 제작을 거부한다. `studio_action`으로 `cancel_job`을 호출하면 반영 직전까지 취소할 수 있다.

명령 구조는 `tools/list`에 포함된다. MCP 조회에는 모델 호출이 없다. 생성과 시각 검증을 지시하는 명령은 CLI와 같은 계정과 참조 자료를 사용한다. 연결한 클라이언트가 프로젝트 데이터와 편집 화면을 읽고 편집 명령을 실행할 수 있으므로 신뢰하는 클라이언트만 연결한다.

`test:creative`는 별도 프로젝트에서 숨김 에디터를 열고 [로컬 제작과 전투 검증](../../docs/creative.md)을 실행한다. 에디터에 직접 연결한 상태여야 하는 `test:native`와 별개로 실행하며, 두 검사 모두 추가 ChatGPT 호출이 없다.

숫자 설정과 필수 메시 역할이 있는 네이티브 게임을 `MAHA_NATIVE_PROJECT`에 지정하고 `npm.cmd --prefix tools/studio-agent run test:game`을 실행하면 데이터와 에셋 복사본으로 숨김 Studio를 연다. 실제 DX12 어댑터와 디버그 레이어에서 CLI·MCP 설정 변경, 잘못된 요청 거부, 장면 이동, 실행 취소와 저장본 보존을 확인한다. 게임 빌드·실행이나 모델 호출은 하지 않는다. 기본 실행 파일 경로는 `out/build/windows-build-test/Release`이며 `MAHA_BIN`으로 지정할 수 있다.

## 검증

```powershell
npm.cmd --prefix tools/agent ci --ignore-scripts --no-audit --no-fund
npm.cmd --prefix tools/studio-agent run check
npm.cmd --prefix tools/studio-agent test
npm.cmd --prefix tools/studio-agent run test:native
npm.cmd --prefix tools/studio-agent run test:creative
```

기본 테스트는 별도 Windows 파이프 서버와 주입한 Codex 응답으로 경계 조건을 검사한다. `test:native`는 `MAHA_STUDIO_PIPE`에 지정한 실제 편집기에서 프로젝트를 열어 둔 상태로 실행한다. 선택과 패널을 바꾸지 않은 채 CLI 및 MCP 상태, 명령 목록, PNG와 만료된 context 거부를 검사한다. 두 테스트는 모델을 호출하지 않는다. 엔진의 `script_editor` CTest는 CLI와 DX12 Player로 기본 규칙, 새 규칙, 재시작, 오류 거부 뒤 기존 동작과 실행 취소를 확인한다.
