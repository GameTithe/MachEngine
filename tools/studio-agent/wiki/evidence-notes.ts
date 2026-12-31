import type { Evidence } from "./evidence.ts";

// Project names and requirements are data. Only this renderer supplies Markdown delimiters and links.
export function plain(value: unknown, max = 120): string {
    const text = String(value).toWellFormed().replace(/[\p{Cc}\p{Cf}\p{Zl}\p{Zp}]/gu, " ")
        .replace(/[!&*<>[\]\\`|~$%{}]/g, c => String.fromCharCode(c.charCodeAt(0) + 0xfee0))
        .replace(/\b(https?|file|data|javascript|obsidian):/gi, "$1：")
        .replace(/\s+/g, " ").trim();
    return text.length > max ? text.slice(0, max - 1).toWellFormed() + "…" : text;
}

const code = (value: unknown, max = 120) => value === undefined ? "—" : "`" + plain(value, max) + "`";
const short = (value?: string) => code(value?.slice(0, 12));
const labels: Record<string, string> = {
    "game.target": "C++ 게임 모듈",
    "preset.id": "프리셋", "preset.version": "프리셋 버전", "target": "실행 대상",
    "engine.version": "엔진 버전", "engine.source_revision": "엔진 소스", "engine.engine_api": "엔진 API",
    "engine.source_hash": "엔진 소스 해시", "engine.luau_revision": "Luau 리비전", "engine.toolchain_lock_hash": "도구 버전 해시",
    "bindings.render.style": "렌더링", "bindings.camera.primary": "카메라", "bindings.control.player": "조작",
    "bindings.movement.player": "이동", "bindings.aim.player": "조준", "bindings.rules.main": "게임 규칙",
    "settings.movement_speed": "이동 속도 (m/s)", "settings.simulation_hz": "초당 시뮬레이션 틱",
    "settings.module_settings.movement_mode": "이동 키", "settings.module_settings.aim_mode": "조준 방식",
    "settings.module_settings.camera_distance": "카메라 거리 (m)", "settings.module_settings.rotation_speed": "회전 속도",
    "settings.module_settings.combat_enabled": "전투 사용", "settings.module_settings.navigation_enabled": "길 찾기 사용",
    "settings.toon.ambient": "툰 환경광", "settings.toon.shadow_strength": "그림자 강도", "settings.toon.softness": "그림자 부드러움",
    "settings.toon.face_fill": "얼굴 보정광", "settings.toon.light_lux": "조도 (lux)", "settings.toon.exposure_ev": "노출 (EV)",
    "settings.combat.rules.windup_ticks": "공격 준비 틱", "settings.combat.rules.active_ticks": "타격 유효 틱",
    "settings.combat.rules.recovery_ticks": "공격 회복 틱", "settings.combat.rules.immunity_ticks": "피격 무적 틱",
    "settings.combat.rules.reach_m": "공격 사거리 (m)",
    "settings.combat.rules.damage": "공격력", "player.id": "플레이어 객체", "player.health": "플레이어 초기 체력",
    "player.model": "플레이어 메시", "player.has_weapon": "무기 연결", "player.weapon": "무기 메시",
    "enemy.id": "적 객체", "enemy.health": "적 초기 체력", "enemy.model": "적 메시",
    "combat.gameplay": "플레이어 전용 Luau", "combat.script": "전투 전용 Luau",
    "combat.gameplay_sha256": "플레이어 코드 해시", "combat.script_sha256": "전투 코드 해시",
    "scene.entities": "장면 객체", "scene.collider": "충돌체", "scene.mesh_renderer": "메시 렌더러",
    "scene.character_motor": "캐릭터 모터", "prefab.sources": "프리팹 원본", "prefab.instances": "프리팹 사본",
    "animation.asset_id": "동작 에셋", "animation.attack_clip": "공격 클립 번호", "animation.hand_joint": "손 관절 번호",
    "animation.motion_set": "모션 세트", "effects.enabled": "활성 이펙트", "assets.registered": "등록 에셋",
    "avatar.method": "캐릭터 제작 방식", "animation.style": "동작 스타일", "animation.cadence": "동작 속도 배율",
    "animation.take": "추출 동작 슬롯", "weapon.shape": "무기 형태", "weapon.method": "무기 제작 방식",
    "weapon.size": "무기 크기 (m)", "weapon.primary": "무기 기본색",
};

function list(values: string[], max = 40, budget = 12 << 10) {
    if (!values.length) return "기록 없음";
    const lines: string[] = [];
    for (const value of values) {
        if (lines.length >= max || (budget -= Buffer.byteLength(value) + 1) < 0) break;
        lines.push(value);
    }
    if (values.length > lines.length) lines.push("", "표시하지 않은 항목 " + (values.length - lines.length) + "개");
    return lines.join("\n");
}

function fieldName(current: Evidence, key: string) {
    return plain(current.gameLabels?.[key] ?? (Object.hasOwn(labels,key) ? labels[key] : key), 80);
}

function summary(current: Evidence, show: RegExp) {
    const lines = Object.entries(current.facts).filter(([k]) => show.test(k))
        .map(([key, v]) => "| " + fieldName(current, key) + " | " + code(v) +
            (current.resolved?.includes(key) ? " (모듈 적용값)" : current.disabled?.includes(key) ? " (비활성)" : "") +
            " | " + code(key) + " |");
    if (!lines.length) return "저장한 항목 없음";
    return ["| 항목 | 저장값 | 대조 키 |", "| --- | --- | --- |", list(lines, current.gameLabels ? 128 : 40, 32 << 10)].join("\n");
}

export function systemNotes(current: Evidence): { name: string; body: string }[] {
    const note = (dir: string, title: string, links: string, ...lines: string[]) => ({
        name: dir + "/" + title,
        body: ["# " + title, "[[프로젝트 지도]] · [[기획 대조]] · [[개발 이력]]", ...lines, "함께 보기 → " + links].join("\n\n"),
    });
    const player = current.facts["player.id"], enemy = current.facts["enemy.id"];
    const roles = new Map<unknown, string>([[player, "플레이어"], [enemy, "적"]]);
    const modules = current.modules.map(m => "- " + code(m.id) + " " + code(m.version) + (m.direct ? " · 직접 선택" : " · 의존성"));
    if (current.gameLabels) for (const [key,id] of Object.entries(current.facts)) {
        if (key.startsWith("game.roles.")) roles.set(id, key.slice("game.roles.".length));
    }
    const entities = current.entities.map(e => "| " + plain(e.name || roles.get(e.id) || "이름 없음", 64) +
        (current.gameLabels && roles.has(e.id) ? " · " + code(roles.get(e.id)) : "") + " | " +
        code(e.id) + " | " + code(e.position) + " | " + code(e.parent) + " | " + code(e.mesh) + " |");
    const events: Record<string, string> = {
        player_slash: "플레이어 검격 신호", player_attack_started: "공격 시작", player_hit: "명중",
        player_death: "적 처치", startup: "장면 시작",
    };
    const effects = current.effects.map(e => "- " + (Object.hasOwn(events, e.trigger) ? events[e.trigger] : "이벤트")
        + " " + code(e.trigger) + " → " + code(e.id) + (e.style ? " · 제작 스타일 " + code(e.style, 32) : "")
        + (e.color ? " · 색 " + code(e.color, 16) : "") + (e.arc !== undefined ? " · 원호 " + code(e.arc + "°") : "")
        + (e.enabled ? e.loop ? " · 반복" : " · 한 번" : " · 꺼짐"));
    const assets = current.assets.map(a => "- " + code(a.id) + " · " + code(a.source) + " · 기록 " + short(a.hash));
    return [
        note("02 시스템", "모듈과 입력", "[[플레이어와 전투]] · [[장면과 프리팹]]",
            "프로젝트 설정은 `project.maha.json`, 엔진 지정은 `engine.maha.json`을 기준으로 합니다. 표에 없는 모듈 기본값은 엔진 버전에 따라 달라질 수 있습니다.",
            summary(current, /^(preset\.|target$|game\.target$|engine\.|bindings\.|settings\.(?!combat\.))/),
            current.lockHash ? "## 모듈 잠금\n\n`modules.lock.json` · " + short(current.lockHash) :
                "## 선택한 모듈\n\n잠금 파일이 없어 직접 선택한 모듈만 표시합니다.", list(modules, 128, 32 << 10)),
        current.gameLabels ? note("02 시스템", "플레이어와 전투", "[[모듈과 입력]] · [[장면과 프리팹]] · [[모델과 연출]]",
            "게임은 " + code(current.facts["game.target"]) + " 모듈로 실행됩니다. 장면의 이름 옆에 연결된 역할이 표시됩니다.",
            "## 게임 설정", "`studio.game`에서 저장한 값입니다. 선택지는 0부터 시작하고 색은 RGB 정수입니다.",
            summary(current, /^game\.values\./),
            "## Luau 규칙", "규칙이 바뀌면 코드 해시가 갱신됩니다. 원문은 편집기의 게임 코드에서 확인하세요.",
            summary(current, /^game\.rules\./)) :
        note("02 시스템", "플레이어와 전투", "[[모듈과 입력]] · [[장면과 프리팹]] · [[모델과 연출]]",
            "플레이어는 적을 제외한 캐릭터 모터와 장비의 소유자로 식별합니다. 체력은 저장한 시작값입니다.",
            summary(current, /^(player|enemy|settings\.combat)\./),
            "## Luau 연결", "플레이어의 `gameplay_update`는 `settings.combat.gameplay`, 공통 전투 판정은 `settings.combat.script`에서 재정의합니다. 표의 true는 프로젝트에 코드가 있다는 뜻입니다.",
            summary(current, /^combat\./)),
        note("03 콘텐츠", "장면과 프리팹", "[[플레이어와 전투]] · [[모델과 연출]]",
            "현재 장면 " + short(current.sceneHash) + " · 원본은 `primitive.scene.json`이며 저장된 편집본이 있으면 `settings.scene_snapshot`에서 선택합니다.",
            summary(current, /^(scene|prefab)\./),
            "프리팹은 `settings.editor.prefabs.sources`의 원본과 각 원본의 `instances`를 셉니다.",
            "## 배치\n\n| 이름 | 객체 ID | 부모 기준 위치 (m) | 부모 ID | 메시 |\n| --- | --- | --- | --- | --- |\n" + list(entities, 96, 40 << 10)),
        note("04 에셋", "모델과 연출", "[[장면과 프리팹]] · [[플레이어와 전투]]",
            "## 동작과 이펙트", summary(current, /^(assets|animation|effects|weapon|avatar)\./),
            ...(current.gameLabels ? ["게임 코드로 재생하는 동작과 효과는 플레이 화면에서 확인하세요."] : [
                "클립과 손 관절은 `settings.combat.animation`, 이펙트 발동 조건은 `settings.combat.effects`에 저장됩니다.",
                "모션 세트는 공격, 대기, 걷기, 달리기, 점프 클립을 사용합니다. 제작 설정은 `settings.project_sections`의 `studio.creative` 기록을 따릅니다.",
                list(effects, 20, 8 << 10)]), "## 에셋 원본",
            "`.maha/assets/records`의 등록 정보입니다. 메시와 동작 에셋 ID로 사용처를 찾을 수 있습니다. 파일의 재생 여부는 별도 검증이 필요합니다.",
            list(assets, 96, 32 << 10)),
    ];
}

export function describeChanges(current: Evidence, previous?: Evidence): string[] {
    if (!previous || previous.id !== current.id) return [
        "기준 기록 · " + plain(current.name) + " · 장면 객체 " + current.entities.length + "개 · 등록 에셋 " + current.assets.length + "개",
    ];
    if (current.fingerprint === previous.fingerprint) return [];
    const changes: string[] = [];
    const keys = new Set([...Object.keys(current.facts), ...Object.keys(previous.facts)]);
    for (const key of keys) {
        const a = previous.facts[key], b = current.facts[key];
        if (a !== b) changes.push(fieldName(current,key) + " " + code(a, 40) + " → " + code(b, 40));
    }
    const before = new Map(previous.entities.map(e => [e.id, e]));
    for (const e of current.entities) {
        const old = before.get(e.id);
        if (!old) changes.push("객체 추가 " + code(e.name || e.id));
        else if (old.hash !== e.hash) {
            const fields = { name: "이름", parent: "부모", position: "위치", rotation: "회전", scale: "크기", color: "색", mesh: "메시" };
            const key = (Object.keys(fields) as (keyof typeof fields)[]).find(k => old[k] !== e[k]);
            changes.push("객체 변경 " + code(e.name || e.id, 48) +
                (key ? " · " + fields[key] + " " + code(old[key], 48) + " → " + code(e[key], 48) : ""));
        }
        before.delete(e.id);
    }
    for (const e of before.values()) changes.push("객체 제거 " + code(e.name || e.id));
    if (JSON.stringify(previous.modules) !== JSON.stringify(current.modules)) changes.push("선택 모듈 또는 잠긴 모듈 변경");
    const describeEffect = (effect: Evidence["effects"][number]) =>
        [effect.style ?? effect.id, effect.color, effect.arc === undefined ? undefined : effect.arc + "°",
        effect.enabled ? effect.loop ? "반복" : "한 번" : "꺼짐"].filter(Boolean).join(" ");
    const fx = new Map(previous.effects.map(e => [e.trigger, e]));
    for (const e of current.effects) {
        const old = fx.get(e.trigger);
        if (JSON.stringify(e) !== JSON.stringify(old)) changes.push("이펙트 " + code(e.trigger, 36) + " · "
            + code(old && describeEffect(old), 64) + " → " + code(describeEffect(e), 64));
        fx.delete(e.trigger);
    }
    for (const trigger of fx.keys()) changes.push("이펙트 해제 " + code(trigger));
    const assets = new Map(previous.assets.map(a => [a.id, a.hash]));
    for (const item of current.assets) {
        if (item.hash !== assets.get(item.id)) changes.push((assets.has(item.id) ? "에셋 등록 정보 변경 " : "에셋 등록 ")
            + code(item.id) + " · " + code(item.source, 80));
        assets.delete(item.id);
    }
    for (const id of assets.keys()) changes.push("에셋 등록 해제 " + code(id));
    if (!changes.length) changes.push("프로젝트 또는 관련 파일 변경 · " + short(previous.fingerprint) + " → " + short(current.fingerprint));
    return changes.length <= 12 ? changes : [...changes.slice(0, 11), "그 외 " + (changes.length - 11) + "건"];
}
