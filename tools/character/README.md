# MachEngine 3D 모델 생성 도구

MachStudio의 **AI 에셋** 패널에서 모델 생성부터 등록·배치까지 처리한다. 창을 닫았다면 **창 → AI 에셋 스튜디오**에서 연다. 도킹 영역이 작으면 **크게 보기**를 누른다. 생성과 검사는 별도의 숨김 Python 프로세스에서 진행한다.

## AI 에셋 사용법

원화나 4면도가 나오면 검수 중에도 라이브러리에 표시된다. 검수에서 중단된 항목도 카드 또는 대기열 행을 눌러 이미지와 점수, 중단 사유를 확인할 수 있다. 보정 전 이미지도 선택할 수 있다. 이전 작업은 프로젝트에 남은 이미지와 검사 기록을 패널을 열 때 다시 읽는다. 보기만 해서는 생성 요청이 발생하지 않는다. 장면 배치는 등록된 3D 모델에서 가능하다.

1. **스타일**에서 프로젝트 기본 프리셋을 선택한다. 기본 8종을 복사해 화풍, 신체 비율, 재질, 색상, 디테일, 추가 지침과 참고 이미지 최대 3장을 지정할 수 있다. 미리보기는 원화만 생성한다. 작업을 큐에 넣을 때 프리셋 버전과 참조를 복사하므로 나중에 스타일을 바꿔도 대기 작업은 유지된다.
2. **생성 → 개별**에서 카테고리와 시도 횟수를 정하고 프롬프트, 참고 이미지 또는 둘 다 입력한 후 **생성 시작**을 누른다. 이미지만 주면 입력을 원화로 검사한다. 원화와 4면도는 Codex CLI의 ChatGPT 로그인으로 만들며 계정 사용량이 발생한다. GPT 시각 검증을 꺼도 이미지 생성에는 ChatGPT가 필요하다. 사용자는 입력한 내용과 참조 이미지를 전송할 수 있어야 한다.
3. **벌크**에서는 항목마다 시도 횟수(1~99), 카테고리와 스타일을 정한 다음 대기열에 넣는다. **대기열**에서 실행한다. 해당 시점의 대기 항목을 순서대로 처리하고 실행 중 추가한 항목은 다음 실행에 포함한다. 프로젝트 간에도 Pixal3D와 Blender 모델링 작업은 한 번에 하나만 실행한다.
4. **라이브러리**에서 이름·태그·폴더·프롬프트로 검색하거나 카테고리, 하위 폴더, 즐겨찾기와 정렬 방식을 선택한다. 카드를 선택해 3D, 원화·버전 비교, 이력, 품질과 정보를 본다. 등록된 카드를 장면 바닥으로 끌거나 **장면에 배치**를 누른다. 객체 배치와 툰 조명 변경은 장면 초안의 실행 취소 대상이다. 생성·스타일·라이브러리의 변경은 프로젝트에 따로 저장된다.
5. 원본이나 변환기가 바뀌면 **장면에 배치** 자리에 **다시 가져오기**가 표시된다. 장면을 먼저 저장하고 실행한다. 설정이나 변환기만 바뀐 경우 모델 ID와 기존 품질 점수를 유지한다. 모델 원본이 달라지면 예전 사본을 보관하고 새 버전으로 표시한다.

### 검증과 자동 복구

- 원화와 4면도를 검사한 뒤 3D 생성을 시작한다. 자체 완결형 GLB의 메시, 텍스처, 관절과 가중치, 크기, 원점 및 부위 경계를 검사한다. Blender가 CPU로 정면·왼쪽·뒤·오른쪽·위·아래를 렌더링한다. **GPT 시각 검증**이 켜져 있으면 검수 이미지, 원화와 설명을 ChatGPT로 보내 일치도·형태·텍스처·일관성을 평가한다. 요청한 검수가 실패하면 자동 등록을 보류한다.
- **자동 복구**는 원본을 보존한다. Blender 수정본은 재검사에서 개선되고 리그와 재질 등이 유지돼야 채택한다. 생성 중 원화·4면도 수정 또는 특정 부위·전체 재생성은 시도당 합계 2회까지 진행한다. 정상 부위는 같은 입력과 시드의 캐시를 사용한다. 기존 GLB의 **검사 시작**은 모델링을 새로 요청하지 않고 검사와 안전한 로컬 보정을 수행한다. 검사 결과는 새 버전으로 남는다. 기본 버전을 바꾸려면 검사 결과를 열고 **등록 · 적용**을 누른다.
- 치명적 오류가 있으면 점수와 무관하게 등록을 차단한다. 90점 이상은 자동 승인, 80~89점은 사용 가능, 65~79점은 부분 보정 권장, 65점 미만은 재생성 권장이다. 생성 항목의 모든 시도가 끝나면 통과한 후보 중 고득점순으로 한 개만 자동 등록한다. 동점은 복구 횟수가 적은 순, 시도 순서로 정한다. 더 좋은 기존 버전은 유지한다. 통과한 과거 버전을 다시 기본 지정해도 이미 장면에 놓은 객체의 AssetDB ID는 바뀌지 않는다.
- 미리보기는 실제 GLB·glTF를 DX12에서 기본 자세로 그린다. 툰·PBR, 와이어프레임, 노멀, 텍스처, UV, 골격, 여섯 시점, 회전, 확대·이동, 조명과 배경을 지원한다. 비교에는 저장된 이미지를 사용한다. 게임 플레이의 조명·그림자·애니메이션은 Player에서 검증한다. 생성 중 또는 GPU 메모리 예산이 부족할 때는 미리보기 렌더링을 최대 480px·20FPS로 제한한다.
- 대기열에서 점수가 나온 실패 후보를 누르면 해당 버전의 **품질** 탭이 열린다. 사용자가 **재시도**하면 품질 미달은 새 시드와 별도 작업 폴더에서 다시 시작한다. 통신 오류는 이전 단계부터 이어가고 등록 오류는 변환·등록만 반복한다. 재시도는 대기열에 추가되며 **실행**을 눌러야 시작한다.

### 보관 및 재개

- 숨김 폴더 `.maha/studio/`의 `library.json`에 프로젝트별 큐·후보·현재 버전·스타일을 기록한다. `jobs/`에는 승인된 입력과 단계별 검사 결과, 렌더·메시 중간 파일이 남는다. `refs/`, `styles/`, `versions/`, `models/`, `imports/`와 `thumbs/`는 참고 이미지, 버전별 자료, 원본 사본과 썸네일을 보관한다. 모델이 많으면 디스크 사용량도 커진다. 공유·백업할 때 입력 문장과 이미지가 포함된다는 점에 유의한다.
- 등록 시 `assets/generated/<내용 해시>.glb`를 만들고 기존 `assetcook`과 AssetDB를 사용한다. 경로의 원본을 직접 편집했다면 이전 모델을 새 경로에 복원해 사용자 파일을 보호한다. 기존 프로젝트는 패널을 열거나 새로고침할 때 등록 모델부터 읽는다. 예전 외부 도구에서 등록한 모델은 등록된 GLB와 메타데이터가 있는 범위까지 표시한다. 이전 작업창의 대기열과 프롬프트를 자동으로 전송하지 않는다.
- **일시 정지**는 현재 시도 후 멈춘다. 에디터만 닫으면 이미 시작한 작업이 계속될 수 있다. PC를 끄려면 대기열이 멈춘 것을 확인한다. 작업이 중단되면 대기 상태로 복구한다. 대기열에서 **재개**를 눌러 저장된 단계부터 이어간다. 등록 도중 중단된 경우에는 기존 등록 결과를 먼저 확인한다. 실패 상태인 항목은 **재시도**를 눌러 대기열에 다시 넣을 수 있다.
- **기존 작업창 · 툰 조명**에서 이전 수동 승인 도구와 조명 편집기를 사용할 수 있다. 기존 도구의 큐는 저장소 `out/character-jobs/<project-id>`에 별도로 남는다. 장면 변경을 저장한 후 새로고침하면 해당 도구로 등록한 모델도 라이브러리에서 읽을 수 있다.

## 환경

- Python 3.12에서 `python -m pip install -r tools/character/requirements.txt`로 클라이언트를 준비한다.
- MachStudio는 `MAHA_CHARACTER_PYTHON`에 지정한 Python 절대 경로, 사용자 폴더의 `MachAI/.venv/Scripts/python.exe`, PATH의 Python 순으로 찾는다. `codex login status`에서 ChatGPT 로그인을 확인한다. 개발용 MachStudio와 같은 폴더의 `assetcook.exe` 및 저장소의 `tools/character`가 필요하다.
- Blender 5.3 실행 파일을 PATH 또는 BLENDER 환경 변수로 지정한다.
- GPU 작업은 로컬 [ComfyUI](https://github.com/Comfy-Org/ComfyUI/tree/908b255d84823bcd8449ce149bdd1ef3706a6490)에서 수행한다. 서버 환경에 GPU용 PyTorch 및 ComfyUI requirements를 설치한다. 기본 연결 주소는 127.0.0.1의 8197 포트다.
- [Comfy-Org/Pixal3D](https://huggingface.co/Comfy-Org/Pixal3D/tree/main)의 다음 경로를 ComfyUI/models 아래 그대로 배치한다. 별도 외부 노드는 필요 없다.

```text
diffusion_models/pixal3d_multiview_int8_convrot.safetensors
clip_vision/dino_v3_L_naf_fp32.safetensors
vae/trellis_2_shape_vae_bf16.safetensors
vae/trellis_2_texture_vae_bf16.safetensors
```

불투명 원화는 [BiRefNet](https://huggingface.co/Comfy-Org/BiRefNet/tree/main/background_removal)의 background_removal/birefnet.safetensors가 추가로 필요하다. 사용·배포 전 모델별 조건을 확인한다.

```powershell
python ComfyUI/main.py --listen 127.0.0.1 --port 8197 --disable-auto-launch --lowvram --reserve-vram 1.2
```

## 기존 3D 모델 작업창

```powershell
python tools/character/studio.py --job jobs/cat --project C:/Games/Test --assetcook C:/bin/assetcook.exe
```

- **개별**에서 카테고리를 고르고 프롬프트, 이미지 또는 둘 다 입력하고 시도 횟수(1~99)를 정한 뒤 **생성 시작**을 누른다.
- **벌크**에서는 입력마다 카테고리와 횟수를 바꿔 **큐에 추가**로 쌓고 **대기 큐 실행**을 누른다. 실행 당시 대기 중인 항목만 순서대로 처리한다. 실행 중 추가한 항목은 다음 실행까지 대기한다.
- 프롬프트만 있으면 원화를 만들고 이미지가 함께 있으면 참고해 수정한다. 이미지만 입력하면 그 이미지를 원화로 사용한다. 시작하면 4면 생성, 카테고리별 메시 생성, Blender 후처리, 프로젝트가 지정된 경우 에셋 등록까지 진행한다. 장면 배치는 별도다.
- 같은 큐는 한 시도씩 실행한다. Windows에서는 여러 프로젝트와 CLI가 같은 GPU 잠금을 공유한다. Pixal3D 실행부터 Blender 종료까지 모델링은 한 건씩 처리한다. ChatGPT 이미지 생성은 잠금을 사용하지 않는다.
- 횟수만큼 독립된 결과를 만든다. 시도마다 ChatGPT 이미지 생성 요청이 1~2회 발생한다. 큐는 `queue.json`, 입력 사본은 `inputs/`, 결과·진행 기록은 `attempts/<id>/`에 보관한다. 실패해도 다음 작업을 계속한다. **실패 재시도** 후 **대기 큐 실행**으로 완료된 단계를 재사용한다.
- **이번 시도 후 멈춤**은 진행 중인 시도를 끝낸 뒤 대기열을 보존한다. 재시작 시 자동 전송하지 않는다. 기존 인간형 캐릭터 전용 수동 작업창은 `--manual`로 실행한다.

## 카테고리와 공통 프롬프트

`categories.py`에서 카테고리별 설명, 원화 지시문, 목표 삼각형 수와 크기를 함께 관리한다. 원화 생성, 참고 이미지 수정, 4면 생성, 캐릭터 부위 상세 생성은 같은 조명·효과 규칙을 사용한다. 균일한 색과 투명 배경을 요청하고 발광·반사광·그림자·파티클 등 효과를 제외한다. 업로드한 원본 파일은 변경하지 않는다. 생성 모델이 지시를 따랐는지는 결과에서 확인한다.

| 카테고리 | CLI 키 | 생성 지침 | 기본 크기 | 목표 삼각형 |
| --- | --- | --- | --- | --- |
| 인간형 캐릭터 | character | 전신 A포즈, 빈손, 손가락과 발 보이기, 무기·소품 제외 | 키 1.8 m 기준 | 60,000 |
| 동물·크리처 | creature | 종에 맞는 자세, 꼬리와 다리 분리 | 1.5 m | 45,000 |
| 무기 | weapon | 사용자·거치대 없이 손잡이 아래로 세우기 | 1 m | 18,000 |
| 소품·아이템 | prop | 온전한 물건 하나, 손과 받침대 제외 | 0.5 m | 16,000 |
| 건축·환경 | environment | 장면 전체가 아닌 배치 가능한 단일 모듈 | 4 m | 50,000 |
| 탈것 | vehicle | 탑승자 없이 정지, 바퀴와 차체 형태 유지 | 4.5 m | 55,000 |

- 자동 작업창은 인간형만 전신·머리·상체·하체를 생성한 뒤 조립하고 초기 리그를 만든다. 나머지는 4면도 한 장에서 정적 메시 하나를 생성한다. 정적 모델은 비율을 유지한 채 가장 긴 축을 표의 크기로 맞추고 원점을 바닥 중앙에 둔다. 동물 골격, 바퀴 회전, 무기 장착점 등은 생성하지 않는다.
- `queue.json`에 시도별 카테고리를 저장하고 재시도 시 보존한다. 기존 작업에 카테고리가 없으면 `character`다. `build.json`에서 실제 생성 설정과 삼각형 수를 확인할 수 있다.
- CLI는 원화, 4면도, 메시 생성 명령에 같은 `--category`를 준다. 생략하면 캐릭터다. 정적 모델에는 `--rig`, 인체 부위 입력, `fast` 외의 품질을 지정할 수 없다.

```powershell
$tool = 'tools/character/pipeline.py'
python $tool concept --category prop --prompt '청록색 나무 보물상자' --output chest.png
python $tool turnaround --category prop --reference chest.png --approve --output chest-views.png
python $tool build --category prop --sheet chest-views.png --approve --auto-runtime --job jobs/chest
```

## 원화와 피드백

이미 승인한 가로형 4면 PNG가 있으면 바로 build로 진행한다. 작업창의 원화·피드백·4면·상세 생성은 Codex CLI의 ChatGPT 로그인을 사용한다. Windows에서는 `MAHA_CHARACTER_PYTHON`에 Python 실행 파일의 절대 경로를 지정하거나 `%USERPROFILE%\MachAI\.venv\Scripts\python.exe`에 의존성을 설치한다. 둘 다 없으면 PATH에서 Python을 찾는다.

1. 이미지 생성이 가능한 최신 Codex CLI를 설치하고 같은 Windows 계정에서 `codex login`으로 ChatGPT에 로그인한다. `codex login status`에 `Logged in using ChatGPT`가 나오는지 확인한다. 다른 계정으로 로그인했다면 사용할 계정으로 다시 로그인한다.
2. 기본 창은 위의 개별 또는 벌크 순서를 따른다. 수동 모드에서만 작업창을 열고 설명을 입력한 뒤 **새 원화 생성**을 눌러 전송을 승인한다. ChatGPT의 Codex 사용 한도가 적용된다. 피드백에는 선택한 원화와 수정 요청을 사용한다.
3. 수동 모드에서 원화가 마음에 들면 **원화 승인 · 4면 생성**을 누른다. 4면을 확인하고 **승인 · 3D 생성 / 재개**를 누른다.

CLI의 concept, turnaround, detail도 기본값은 `--provider codex`다. API 사용은 `--provider api`를 명시할 때만 가능하며 별도의 OPENAI_API_KEY와 요금이 필요하다. 로그인 또는 생성 실패 시 API로 자동 전환하지 않는다. 새 결과 경로를 사용해 이전 승인본을 보존한다.

```powershell
$tool = 'tools/character/pipeline.py'
python $tool concept --prompt '민트색 우주 택배 고양이, 주황색 우주복' --output cat.png
python $tool concept --reference cat.png --prompt '배낭을 파란색으로 변경' --output cat2.png
python $tool turnaround --reference cat2.png --approve --output views.png
```

## 로컬 생성과 등록

정면, 왼쪽을 보는 옆면, 후면, 오른쪽을 보는 옆면 순서의 동일 폭 4칸을 사용한다. 일정한 비율과 자세, 투명 배경을 확인한다. 대상이 칸 경계를 넘으면 원화를 다시 준비한다.

```powershell
python $tool build --sheet views.png --approve --job jobs/cat --rig
python $tool publish --job jobs/cat --approve --project C:/Games/Test --assetcook C:/bin/assetcook.exe
python -m unittest discover -s tools/character
```

- 기본 형상 1024, 텍스처 1024, 목표 삼각형 수는 카테고리에 따라 다르다. --texture 0은 무재질 검증용이고 --resolution 1536은 더 많은 GPU 메모리를 사용한다.
- --head-sheet로 목을 포함한 고해상도 머리 4면 원화를 추가할 수 있다. 전신과 순차 생성하고 목에서 겹치는 두 메시로 정렬한다. 봉합이나 리토폴로지, 애니메이션 클립은 별도 작업이다. --rig는 A 자세 기반 초기 골격을 추정하므로 관절과 가중치를 검토한다.
- job 아래에 원본 GLB, workflow.json, history.json을 보관한다. 동일 조건으로 재시작하면 대기 중인 작업을 조회하거나 성공한 원본을 재사용한다. 서버 재시작 등으로 대기 ID가 사라졌을 때만 --retry를 사용한다. 클라이언트를 닫아도 GPU 작업은 계속된다. 같은 job에는 한 번에 한 프로세스만 쓴다.
- preview.png와 model.glb를 확인한 후 publish를 실행한다. 프로젝트의 assets/generated에 내용 기반 경로로 저장하고 assetcook을 호출한다. 프로젝트 설정의 render.style이 maha.render.toon이면 사용하는 재질별 .variants.json을 생성한다. 동일 GLB를 다시 등록하면 기존 UUID를 유지한다. 출력 asset_id로 에셋을 찾는다. 장면에 배치하거나 프리팹으로 저장하는 단계는 별도다.

## 인간형 캐릭터 품질 프리셋

| 품질 | 전신 기준 메시 이후 추가로 생성하는 부위 |
| --- | --- |
| fast | 없음. CLI 기본값 |
| standard | 머리 |
| high | 머리, 상체와 의상, 하체 |
| ultra | high와 손. 별도 헤어 원화를 제공하면 헤어도 추가 |

```powershell
python $tool detail --reference views.png --part head --approve --output head.png
python $tool build --sheet views.png --quality high --head-sheet head.png --approve --rig --job jobs/cat
python $tool detail --reference views.png --part hands --approve --output glove.png
python $tool build --sheet views.png --quality ultra --head-sheet head.png --hands-sheet glove.png --approve --rig --job jobs/cat
```

- 부위 생성은 투명 전신 4면도가 필요하다. 목과 허리 높이를 찾고 머리·상체·하체를 자동으로 자른다. 자동 분할은 원화 해상도를 유지한다. 세부 묘사를 새로 그리려면 detail과 --head-sheet, --upper-sheet, --lower-sheet를 쓴다. 별도 원본은 job/sheets 밖에 보관한다.
- ultra의 손은 손목이 위로 향하는 한 손 4면도가 필요하다. 좌우 대칭으로 복제한다. 헤어는 --hair-sheet로 선택한다. 모자나 머리카락이 이미 포함된 머리에 추가하면 겹칠 수 있다.
- 텍스처를 구운 Pixal 원본 중 1만 삼각형 이상이고 정점 수가 삼각형 수의 90%를 초과하면 UV가 지나치게 갈라졌다고 추정한다. 이때 해당 부위만 다른 시드로 한 번 재시도한다. 두 번째도 실패하면 이전 모델을 보존하고 중단한다. 원화를 검토한 뒤 CLI에서 --hands-seed 1234 또는 --lower-seed 1234처럼 해당 부위의 시드만 변경해 재개할 수 있다. 이 기준은 경험값이라 미리보기 검토가 필요하다. build.json의 piece_seeds에서 실제 사용한 시드를 확인한다.
- Blender는 전신의 부위별 범위에 맞춰 메시를 정렬하고 UV를 유지한다. 감량 후 접합부에 교차하는 삼각형이 없으면 중단한다. 정적 교차 검사로 동작 중의 틈이나 관통을 판정할 수는 없다. build.json에서 실제 삼각형 수와 사용한 원본을 확인한다.
- 툰 프로젝트는 settings.toon 아래 ambient, shadow_strength, softness, face_fill을 0~1로 설정할 수 있다. 기본값은 각각 0.40, 0.85, 0.045, 0.75다. light_direction은 광원을 향하는 3차원 방향, light_lux는 0~1e9다. 기존 GLB는 새 assetcook으로 다시 등록해야 Head 메시 또는 관절 가중치에 따라 얼굴 보정이 적용된다.

## 재현 검증

1. 4면도 두 장으로 서로 다른 job을 생성한다. 원본 메시와 PNG 재질, 미리보기, 리깅을 선택했다면 스킨을 확인한다.
2. 테스트 프로젝트에서 첫 캐릭터, 두 번째 캐릭터, 첫 캐릭터 순으로 publish한다. 첫 번째와 세 번째 응답의 asset_id가 같고 cache_hit가 true인지 확인한다.
3. 툰 프로젝트에서 두 에셋을 참조하는 장면을 검사한다. 생성된 재질에는 얼굴의 밝은 색상을 보존하도록 명암 임계값 0.02와 0.16을 사용한다. 기존에 편집한 재질 파일은 보존한다.
4. MachStudio와 CLI 목록에서 같은 UUID와 경로를 확인하고 정면·측면을 촬영한다. 모델을 불러오는 첫 프레임과 정상 실행 성능은 따로 측정한다.
