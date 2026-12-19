const symbols = {
    add: 'M12 5v14M5 12h14', minus: 'M5 12h14', close: 'M6 6l12 12M6 18 18 6',
    folder: 'M3 5h7l2 3h9v11H3z', down: 'm6 9 6 6 6-6',
    box: 'm12 2 9 5v10l-9 5-9-5V7zM3 7l9 5 9-5m-9 5v10',
    refresh: 'M20 9A8 8 0 1 0 20 15M20 4v5h-5',
    undo: 'm8 5-5 5 5 5M3 10h11a6 6 0 0 1 6 6v3', redo: 'm16 5 5 5-5 5M21 10H10a6 6 0 0 0-6 6v3',
    build: 'M14 5 9 10l5 5 5-5M9 10 3 4l2-2 6 6m2 6 7 7M3 21l5-5M15 4l5 5',
    play: 'm7 4 13 8-13 8z', windows: 'M3 4h18v16H3zM12 4v16M3 12h18',
    picture: 'M3 4h18v16H3zM3 17l6-7 6 6 3-3 3 3M16 8h1',
    capture: 'M3 7h5l2-3h4l2 3h5v13H3zM16 13a4 4 0 1 1-8 0 4 4 0 0 1 8 0',
    expand: 'M4 9V4h5m6 0h5v5m0 6v5h-5m-6 0H4v-5',
    top: 'M4 4h16v16H4zM4 12h16M12 4v16', spark: 'M10 3q1 8 8 9-7 1-8 9-1-8-8-9 7-1 8-9M19 2v6m-3-3h6',
    send: 'M12 20V4m-7 7 7-7 7 7', forward: 'M4 12h16m-6-6 6 6-6 6',
    first_person: 'M19 12a7 7 0 1 1-14 0 7 7 0 0 1 14 0M2 12h6m8 0h6M12 2v6m0 8v6',
    third_person: 'M16 8a4 4 0 1 1-8 0 4 4 0 0 1 8 0M4 21a8 7 0 0 1 16 0M3 4h2M3 4v2m18-2h-2m2 0v2',
    top_down: 'm3 9 9-5 9 5-9 5zM3 14l9 5 9-5M11 9h2',
    module: 'M3 3h7v7H3zM14 3h7v7h-7zM3 14h7v7H3zM14 14h7v7h-7z',
    history: 'M4 9a9 9 0 1 1 1 9M3 4v6h6m3-3v6l3 2',
    actor: 'M16 7a4 4 0 1 1-8 0 4 4 0 0 1 8 0M5 21a7 7 0 0 1 14 0',
    child: 'M5 4v12h14m-4-4 4 4-4 4', delete: 'M4 6h16M9 3h6M6 6l1 15h10l1-15M10 10v7m4-7v7',
};

export const $ = id => document.getElementById(id);
export function el(tag, className, ...children) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    node.append(...children);
    return node;
}

export function icon(key) {
    const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    svg.setAttribute('viewBox', '0 0 24 24');
    svg.setAttribute('aria-hidden', 'true');
    const path = document.createElementNS(svg.namespaceURI, 'path');
    path.setAttribute('d', symbols[key]);
    path.setAttribute('fill', key === 'play' ? 'currentColor' : 'none');
    path.setAttribute('stroke', 'currentColor');
    path.setAttribute('stroke-width', '1.7');
    path.setAttribute('stroke-linejoin', 'round');
    path.setAttribute('stroke-linecap', 'round');
    svg.append(path);
    return svg;
}

export function button(text, action, glyph, cls = '') {
    const node = el('button', cls, el('span', '', text));
    node.type = 'button';
    if (glyph) node.prepend(icon(glyph));
    node.onclick = action;
    return node;
}

const titles = {
    first_person: '1인칭', third_person: '3인칭', top_down: '탑다운', toon: '툰', pbr: 'PBR',
    'camera.primary': '주 카메라', 'control.player': '조작', 'aim.player': '조준', 'movement.player': '이동',
    'render.style': '렌더링', 'rules.main': '게임 규칙', 'maha.control.look': '마우스 시점',
    'maha.control.orbit': '궤도 회전', 'maha.control.top_down': 'WASD · 탑다운',
    'maha.aim.camera_ray': '화면 중앙', 'maha.aim.cursor_ground': '지면 커서',
    'maha.move.character': '캐릭터 모터', 'game.rules.arena': '아레나',
    initial: '생성', edit: '편집', undo: '실행 취소', redo: '다시 실행',
    translation: '위치 (m)', rotation: '회전 (쿼터니언)', scale: '크기', color: '색상 (RGBA)',
    create: '큐브 추가', parent: '부모 변경', delete: '객체 삭제',
};
export const label = id => Object.hasOwn(titles, id) ? titles[id] : id;
export const profile = id => id.split('.').slice(1).map(label).join(' · ');
export const short = id => id.replace(/^maha\./, '');
const visibility = camera => camera === 'maha.camera.first_person' ? '숨김' : '표시';

function pair(key, value, cls = '') {
    return el('div', 'pair', el('span', '', key), el('span', cls, value));
}

function disclosure(title, data) {
    return el('details', '', el('summary', '', title), el('pre', '', JSON.stringify(data, null, 2)));
}

export function wizard(data, run) {
    const holder = $('inspector');
    holder.replaceChildren();
    const { presets, preset, parameters } = data;
    const current = preset ?? 'action.third_person.toon';
    if (!presets.length) {
        holder.append(el('p', '', '사용할 수 있는 액션 프리셋이 없습니다.'), disclosure('검사 결과', data.unavailable));
        return;
    }
    let [, camera, style] = (presets.find(item => item.id === current) ?? presets[0]).id.split('.');
    if (preset) holder.append(el('h3', 'title', '액션 설정'));
    const segments = [];
    const segment = (title, keys, isCamera) => {
        const group = el('div', 'segments' + (isCamera ? ' camera' : ''));
        for (const key of keys) {
            const node = button(label(key), () => {
                if (isCamera) camera = key;
                else style = key;
                update();
            }, isCamera ? key : null);
            group.append(node);
            segments.push({ node, key, isCamera });
        }
        holder.append(el('fieldset', '', el('legend', '', title), group));
    };
    segment('카메라 시점', ['first_person', 'third_person', 'top_down'], true);
    segment('렌더링 스타일', ['toon', 'pbr'], false);
    const summary = el('div', 'details');
    holder.append(summary);
    const damage = el('input');
    const build = el('input');
    let target;
    const submit = button(preset ? '변경 검토' : '프로젝트 만들기', () => {
        if (preset) run('plan', { preset: target.id, damage: damage.valueAsNumber });
        else run('create', { project: $('name').value.trim(), preset: target.id, build: build.checked });
    }, 'forward', 'primary wide');
    if (preset) {
        const { min, max, value, default: defaultValue } = parameters.damage;
        Object.assign(damage, { id: 'damage', type: 'number', min, max, value, step: 1, required: true });
        damage.oninput = update;
        const reset = button('기본값', () => { damage.value = defaultValue; update(); });
        const fieldLabel = el('label', '', '공용 공격 피해량');
        fieldLabel.htmlFor = 'damage';
        holder.append(fieldLabel, el('div', 'row inline', damage, reset),
            el('small', '', `플레이어와 적에 함께 적용 · ${min}–${max}`));
    } else {
        build.type = 'checkbox';
        holder.append(el('label', 'check row', build, '만든 뒤 빌드하고 실행 화면 캡처'));
    }
    holder.append(submit);
    if (data.unavailable?.length) holder.append(disclosure('사용할 수 없는 프리셋', data.unavailable));
    if (preset) holder.append(disclosure('현재 모듈 잠금', data.lock));
    function update() {
        target = presets.find(p => p.id === `action.${camera}.${style}`);
        for (const { node, key, isCamera } of segments) {
            node.setAttribute('aria-pressed', String((isCamera ? camera : style) === key));
            const id = isCamera ? `action.${key}.${style}` : `action.${camera}.${key}`;
            node.disabled = !presets.some(p => p.id === id);
        }
        summary.replaceChildren();
        if (target) {
            for (const slot of ['control.player', 'aim.player', 'movement.player', 'rules.main']) {
                const provider = target.bindings[slot];
                const changed = preset && data.bindings[slot] !== provider;
                const row = pair(label(slot), label(provider), changed ? 'active' : '');
                row.title = provider;
                summary.append(row);
            }
            summary.append(pair('내 캐릭터 머리', visibility(target.bindings['camera.primary'])),
                pair('연결 모듈', target.activation_order.length + '개'));
        }
        submit.disabled = !target || !!preset && (!damage.validity.valid ||
            (target.id === preset && damage.valueAsNumber === parameters.damage.value));
    }
    update();
}

export function entityLabel(item, enemy) {
    const { components, id } = item;
    if (components.character_motor) return enemy === id ? '적 캐릭터' : '플레이어';
    const type = components.collider?.layer === 'Hurtbox' ? '피격 영역' : components.collider ? '충돌체'
        : components.mesh_renderer ? '메시' : '변환';
    return type + ' ' + id.slice(-4);
}

export function entityPanel(state, item, run) {
    const { id, components } = item;
    const { entities } = state.scene;
    const display = node => entityLabel(node, state.settings.arena.enemy);
    const holder = $('inspector');
    holder.replaceChildren(el('h3', 'title', display(item)), el('small', 'mono', id));
    const plan = (field, value) => run('scene', { entity: id, field, value });
    const fields = el('select');
    fields.setAttribute('aria-label', '편집할 속성');
    for (const key of ['translation', 'rotation', 'scale', ...(components.mesh_renderer ? ['color'] : [])]) {
        fields.add(new Option(label(key), key));
    }
    const inputs = el('div', 'fields');
    const review = button('속성 변경 검토', () => {
        const value = Array.from(inputs.querySelectorAll('input'), input => input.valueAsNumber);
        plan(fields.value, value);
    }, 'forward', 'wide');
    fields.onchange = () => {
        const key = fields.value;
        const names = key === 'color' ? 'RGBA' : 'XYZW';
        const current = key === 'color' ? components.mesh_renderer.color ?? [1,1,1,1] : components.transform[key];
        inputs.replaceChildren();
        const editors = current.map((value, i) => {
            const input = Object.assign(el('input'), { type: 'number', step: 'any', value, required: true });
            input.oninput = () => {
                review.disabled = !editors.every(input => input.validity.valid)
                    || editors.every((input, slot) => input.valueAsNumber === current[slot]);
            };
            inputs.append(el('label', '', names[i], input));
            return input;
        });
        review.disabled = true;
    };
    fields.onchange();
    holder.append(el('h3', '', '로컬 속성'), fields, el('div', 'inline', inputs),
        el('small', '', '장면의 연두색 핸들을 끌어 이동합니다. Shift를 누르면 0.5 단위로 맞춥니다.'), review);
    const parent = el('select');
    parent.setAttribute('aria-label', '부모 객체');
    parent.add(new Option('최상위', ''));
    for (const other of entities) if (id !== other.id) parent.add(new Option(display(other), other.id));
    parent.value = item.parent ?? '';
    const reparent = button('변경 검토', () => plan('parent', parent.value || null));
    reparent.disabled = true;
    parent.onchange = () => { reparent.disabled = (parent.value || null) === item.parent; };
    const remove = button('객체 삭제 검토', () => plan('delete', true), 'delete', 'wide danger');
    remove.disabled = entities.some(other => other.parent === id);
    if (remove.disabled) remove.title = '자식 객체가 연결되어 있습니다.';
    holder.append(el('h3', '', '부모 객체'), parent,
        el('div', 'inline row', el('small', '', '월드 변환 유지'), reparent),
        disclosure('컴포넌트', components), remove);
}

export function modulePanel(state, id) {
    const binding = Object.entries(state.lock.bindings).find(([, item]) => item.provider === id);
    const info = state.lock.modules.find(item => item.id === id);
    const holder = $('inspector');
    holder.replaceChildren(el('h3', 'title mono', id), el('div', 'details',
        pair('설치됨', state.installed.includes(id) ? '예' : '아니요'),
        pair('선택 순서', info ? state.lock.activation_order.indexOf(id) + 1 : '미선택'),
        pair('활성 역할', binding ? label(binding[0]) : '—'),
        pair('실행 검증', info && state.preview ? 'DX12 캡처 확인' : '미확인')));
    if (binding) holder.append(disclosure('제공 계약', binding[1]));
    if (info) holder.append(disclosure('선택 근거와 버전', info));
}

export function diff(state, job) {
    const { plan, change } = job;
    const result = el('div', 'details', pair('기준 리비전', 'r' + plan.base_revision, 'mono'));
    const arrow = (from, to) => `${from} → ${to}`;
    if (plan.history_action) result.append(pair(label(plan.history_action), 'r' + plan.history_revision));
    if (plan.base_profile !== plan.target_profile) {
        result.append(pair('프리셋', arrow(profile(plan.base_profile), profile(plan.target_profile)), 'active'));
    }
    for (const { slot, from, to } of plan.binding_changes) {
        result.append(pair(label(slot), arrow(short(from ?? '—'), short(to ?? '—')), 'mono'));
        if (slot === 'camera.primary' && visibility(from) !== visibility(to)) {
            result.append(pair('내 캐릭터 머리', arrow(visibility(from), visibility(to))));
        }
    }
    const damage = state.parameters.damage;
    const next = plan.candidate.settings.combat.rules?.damage ?? damage.default;
    if (next !== damage.value) result.append(pair('공용 피해량', arrow(damage.value, next), 'active'));
    if (change) {
        const format = value => Array.isArray(value) ? value.join(', ') : (value ?? '최상위');
        result.append(pair('객체', change.id, 'mono'));
        result.append(pair(label(change.field), change.field === 'delete' ? '참조 검사 완료' : change.field === 'create'
            ? format(change.value) : arrow(format(change.before), format(change.value)), 'active'));
    } else if (state.settings.scene_snapshot?.sha256 !== plan.candidate.settings.scene_snapshot?.sha256) {
        result.append(pair('장면', '저장된 상태로 복원'));
    }
    for (const id of plan.removed_modules) result.append(pair('제거', id, 'mono remove'));
    for (const id of plan.added_modules) result.append(pair('추가', id, 'mono add'));
    result.append(pair('최소 재시작 범위', plan.minimum_reload_class_at_phase2 === 'rebuild' ? '네이티브 재빌드' : '세션'));
    return [result, el('p', '', '후보를 빌드하고 DX12 프레임을 확인한 뒤 새 리비전으로 적용합니다.'),
        disclosure('실행 계획과 해시', plan)];
}
