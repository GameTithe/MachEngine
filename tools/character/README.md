# MachEngine 캐릭터 생성 도구

게임 실행과 분리된 Python CLI다. 원화 승인, 4면 입력, Pixal3D Multiview, Blender 후처리, 프로젝트 등록을 독립적으로 실행한다. 작업 중인 모델은 프로젝트 밖에 둔다.

## 환경

- Python 3.12에서 `python -m pip install -r tools/character/requirements.txt`로 클라이언트를 준비한다.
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

## 원화와 피드백

이미 승인한 가로형 4면 PNG가 있으면 바로 build로 진행한다. concept와 turnaround만 OpenAI API에 프롬프트 및 지정한 원본을 전송한다. OPENAI_API_KEY와 이미지 API 사용 권한이 필요하고 요금이 발생할 수 있다. 새 결과 경로를 사용해 이전 승인본을 보존한다.

```powershell
$tool = 'tools/character/pipeline.py'
python $tool concept --prompt '민트색 우주 택배 고양이, 주황색 우주복' --output cat.png
python $tool concept --reference cat.png --prompt '배낭을 파란색으로 변경' --output cat2.png
python $tool turnaround --reference cat2.png --approve --output views.png
```

## 로컬 생성과 등록

정면, 왼쪽을 보는 옆면, 후면, 오른쪽을 보는 옆면 순서의 동일 폭 4칸을 사용한다. 동일 A 자세와 키, 소품 위치와 투명 배경을 확인한다. 캐릭터가 칸 경계를 넘으면 원화를 다시 준비한다.

```powershell
python $tool build --sheet views.png --approve --job jobs/cat --rig
python $tool publish --job jobs/cat --approve --project C:/Games/Test --assetcook C:/bin/assetcook.exe
python tools/character/test_pipeline.py
```

- 기본 형상 1024, 텍스처 1024, 목표 삼각형 60000개다. --texture 0은 무재질 검증용이고 --resolution 1536은 더 많은 GPU 메모리를 사용한다.
- --head-sheet로 목을 포함한 고해상도 머리 4면 원화를 추가할 수 있다. 전신과 순차 생성하고 목에서 겹치는 두 메시로 정렬한다. 봉합이나 리토폴로지, 애니메이션 클립은 별도 작업이다. --rig는 A 자세 기반 초기 골격을 추정하므로 관절과 가중치를 검토한다.
- job 아래에 원본 GLB, workflow.json, history.json을 보관한다. 동일 조건으로 재시작하면 대기 중인 작업을 조회하거나 성공한 원본을 재사용한다. 서버 재시작 등으로 대기 ID가 사라졌을 때만 --retry를 사용한다. 클라이언트를 닫아도 GPU 작업은 계속된다. 같은 job에는 한 번에 한 프로세스만 쓴다.
- preview.png와 model.glb를 확인한 후 publish를 실행한다. 프로젝트의 assets/generated에 내용 기반 경로로 저장하고 assetcook을 호출한다. 프로젝트 설정의 render.style이 maha.render.toon이면 사용하는 재질별 .variants.json을 생성한다. 동일 GLB를 다시 등록하면 기존 UUID를 유지한다. 출력 asset_id로 에셋을 찾는다. 장면에 배치하거나 프리팹으로 저장하는 단계는 별도다.

## 재현 검증

1. 4면도 두 장으로 서로 다른 job을 생성한다. 원본 메시와 PNG 재질, 미리보기, 리깅을 선택했다면 스킨을 확인한다.
2. 테스트 프로젝트에서 첫 캐릭터, 두 번째 캐릭터, 첫 캐릭터 순으로 publish한다. 첫 번째와 세 번째 응답의 asset_id가 같고 cache_hit가 true인지 확인한다.
3. 툰 프로젝트에서 두 에셋을 참조하는 장면을 검사한다. 생성된 재질에는 얼굴의 밝은 색상을 보존하도록 명암 임계값 0.02와 0.16을 사용한다. 기존에 편집한 재질 파일은 보존한다.
4. MachStudio와 CLI 목록에서 같은 UUID와 경로를 확인하고 정면·측면을 촬영한다. 모델을 불러오는 첫 프레임과 정상 실행 성능은 따로 측정한다.
