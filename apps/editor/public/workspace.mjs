import { $, button, diff, el, entityLabel, entityPanel, icon, label, modulePanel, profile, short, wizard } from './controls.mjs';
import { SceneView } from './scene.mjs';

const token = document.querySelector('meta[name=editor-token]').content;
for (const node of document.querySelectorAll('[data-icon]')) node.prepend(icon(node.dataset.icon));

let workspace, state, selected, selectedModule;
let tab = 'scene', showInspector = false, showFrame = false, busy = false;
const scene = new SceneView($('viewport'), id => {
    if (!state) return;
    switchTab('scene');
    select(id);
    $('list').querySelector('.pressed')?.scrollIntoView({ block: 'nearest' });
}, change => submit('scene', change));

async function api(endpoint, body = {}) {
    const response = await fetch('/api/' + endpoint, {
        method: 'POST', headers: { 'Content-Type': 'application/json', 'X-Editor-Token': token },
        body: JSON.stringify(body),
    });
    const reply = await response.json();
    if (!response.ok) throw reply.error;
    return reply;
}

function warn(error, prefix = '') {
    $('notice').hidden = false;
    $('notice').querySelector('span').textContent = prefix +
        (error.code ? `${error.code} · ${error.message}` : '편집기 연결을 확인하고 새로고침하세요.');
    if (!error.code) console.error(error);
}

function status(message) {
    $('status').textContent = message;
}

function lock(value) {
    busy = value;
    document.body.classList.toggle('busy', value);
    for (const selector of ['main', 'header']) document.querySelector(selector).inert = value;
    if (value) $('notice').hidden = true;
}

function modal(title, ...content) {
    $('dialogTitle').textContent = title;
    $('content').replaceChildren(...content);
    $('dialog').showModal();
}

function showPlan(job) {
    const title = { plan: '설정 변경', scene: '장면 편집', undo: '실행 취소', redo: '다시 실행' }[job.op];
    const apply = button('검증 후 적용', () => submit('apply', { source: job.id }), 'forward', 'primary');
    modal(title, ...diff(state, job), el('div', 'row inline',
        button('취소', () => $('dialog').close(), null, 'ghost'), apply));
}

async function watch(id) {
    sessionStorage.setItem('job', id);
    let job;
    for (;;) {
        job = await api('job', { id });
        if (job.finished) break;
        const seconds = Math.floor((Date.now() - job.started) / 1000);
        status(`${job.stage} · ${seconds}초`);
        await new Promise(done => setTimeout(done, seconds < 2 ? 200 : 1000));
    }
    sessionStorage.removeItem('job');
    if (job.error) {
        let prefix = '';
        if (job.created) prefix = '프로젝트를 만들었습니다. ';
        if (job.built) prefix += '빌드는 성공했습니다. ';
        if (job.committed != null) prefix += `r${job.committed}에 변경을 적용했습니다. `;
        // A failed restart can still commit a new recovery revision.
        if (job.op === 'ask' || job.created || job.built || job.committed != null || job.error.code === 'E_STALE_REVISION') {
            await load(job.project);
        }
        warn(job.error, prefix);
        status('작업 결과를 확인하세요.');
        return;
    }
    if (job.plan) {
        if (state?.project !== job.project) await load(job.project);
        showPlan(job);
        status('변경 계획 준비 완료');
        return;
    }
    if (job.op === 'ask') $('prompt').value = '';
    if (job.change) {
        selected = job.change.field === 'delete' ? null : job.change.id;
        showInspector = !!selected;
        tab = 'scene';
    }
    const before = state;
    await load(job.project, !!job.preview && !job.change);
    if (job.op === 'ask') {
        const describe = project => `r${project.revision} · ${profile(project.preset)} · 피해량 ${project.parameters.damage.value}`;
        const changes = [describe(state)];
        if (before?.project === job.project && before.revision === job.revision) changes.unshift(describe(before));
        $('aiReceipt').hidden = false;
        $('aiReceipt').onclick = () => modal('최근 AI 변경',
            el('p', '', changes.join(' → ')),
            el('pre', '', JSON.stringify({ request_id: job.id, usage: job.usage, journal: job.journal }, null, 2)));
    }
    const report = job.usage ? ` · 입력 ${job.usage.input_tokens} / 출력 ${job.usage.output_tokens} 토큰` : '';
    const message = job.op === 'play' ? '플레이어를 종료했습니다.'
        : job.committed != null ? `r${job.committed}에 적용하고 실행 화면을 확인했습니다.`
        : job.preview ? 'DX12 실행 화면을 캡처했습니다.' : '프로젝트를 만들었습니다. 빌드하면 플레이할 수 있습니다.';
    status(message + report);
}

async function submit(op, args = {}) {
    if (busy) return;
    $('dialog').close();
    lock(true);
    try {
        const job = await api('submit', { project: state?.project, revision: state?.revision, op, ...args });
        await watch(job.id);
    } catch (error) {
        warn(error);
        status('작업 상태를 확인하려면 새로고침하세요.');
    } finally {
        lock(false);
    }
}

function projectItems(items) {
    if (!items.length) return [el('p', '', '이 작업 공간에 저장된 프로젝트가 없습니다.')];
    return items.map(project => button(project, () => open(project), 'folder', 'item ghost'));
}

async function projects() {
    if (busy) return;
    lock(true);
    try {
        workspace = await api('workspace');
        modal('프로젝트 열기', el('p', 'mono', workspace.workspace), ...projectItems(workspace.projects),
            button('새 프로젝트', () => open(null), 'add', 'wide'));
    } catch (error) { warn(error); }
    finally { lock(false); }
}

async function open(project) {
    $('dialog').close();
    lock(true);
    try {
        await load(project);
        status(project ? '프로젝트를 열었습니다.' : '로컬 엔진에 연결됨');
    } catch (error) { warn(error); }
    finally { lock(false); }
}

async function load(project, preferFrame = false) {
    const different = state?.project !== project;
    const next = project ? await api('project', { project }) : null;
    if (different) {
        tab = 'scene';
        $('aiReceipt').hidden = true;
        $('search').value = '';
        $('prompt').value = '';
        selected = selectedModule = null;
        showInspector = false;
        scene.fit();
    }
    state = next;
    document.body.classList.toggle('opened', !!state);
    document.title = state ? state.name + ' · MachEngine' : 'MachEngine';
    $('projects').querySelector('span').textContent = state?.name ?? '프로젝트 열기';
    $('runtime').textContent = workspace.software ? 'WARP · DX12' : 'Windows x64 · DX12';
    $('workspace').textContent = workspace.workspace;
    $('recent').replaceChildren(el('h3', '', '기존 프로젝트'), ...projectItems(workspace.projects));
    if (state) {
        sessionStorage.setItem('project', project);
        const { build, history } = state;
        $('revision').textContent = 'r' + state.revision;
        $('undo').disabled = !history.can_undo;
        $('redo').disabled = !history.can_redo;
        $('play').disabled = !build || workspace.software;
        $('play').title = workspace.software ? '하드웨어 DX12가 필요합니다.' : build ? 'Windows 플레이어 실행' : '먼저 빌드하세요.';
        $('capture').disabled = !build;
        $('capture').title = build ? '현재 리비전의 프레임 캡처' : '먼저 빌드하세요.';
        if (!state.scene.entities.some(item => item.id === selected)) selected = null;
        if (!state.installed.includes(selectedModule)) selectedModule = null;
        drawList();
    } else {
        sessionStorage.removeItem('project');
        let i = 1;
        let name = 'MyArena';
        while (workspace.projects.includes(name)) name = 'MyArena' + ++i;
        $('name').value = name;
    }
    drawInspector();
    drawStage(preferFrame);
}

function switchTab(next) {
    if (tab === next) return;
    tab = next;
    $('search').value = '';
    showInspector = false;
    drawList();
    drawInspector();
    drawStage(false);
}

function select(id) {
    if (tab === 'scene') selected = id;
    if (tab === 'modules') selectedModule = id;
    showInspector = !!id;
    drawList();
    drawInspector();
    drawStage(false);
}

function drawList() {
    const list = $('list');
    const filter = $('search').value.toLowerCase().trim();
    const match = (...parts) => parts.join(' ').toLowerCase().includes(filter);
    const title = text => list.append(el('h3', '', text));
    const item = (text, id, glyph, cls = '', extra = '') => {
        const node = button(text, () => select(id), glyph, 'item ghost ' + cls);
        node.classList.toggle('pressed', id === (tab === 'scene' ? selected : selectedModule));
        if (extra) node.append(el('small', '', extra));
        node.title = id;
        list.append(node);
    };
    for (const button of $('tabs').children) button.setAttribute('aria-selected', button.dataset.tab === tab);
    list.replaceChildren();
    $('add').hidden = tab !== 'scene';
    $('search').parentElement.hidden = tab === 'history';
    if (tab === 'scene') {
        const entities = state.scene.entities;
        title('객체 · ' + entities.length);
        function branch(parent) {
            for (const node of entities.filter(item => item.parent === parent)) {
                const name = entityLabel(node, state.settings.arena.enemy);
                if (match(name, node.id)) {
                    const glyph = parent ? 'child' : node.components.character_motor ? 'actor' : 'box';
                    item(name, node.id, glyph, parent ? 'child' : '');
                }
                branch(node.id);
            }
        }
        branch(null);
    } else if (tab === 'modules') {
        const order = state.lock.activation_order;
        title('선택 · 활성화 순서 ' + order.length);
        const slots = Object.entries(state.bindings);
        for (const id of order) {
            const slot = slots.find(([, provider]) => provider === id)?.[0];
            if (match(id, label(slot))) item(short(id), id, 'module', 'mono', slot ? label(slot) : '');
        }
        title('설치됨 · 미선택');
        for (const id of state.installed) {
            if (!order.includes(id) && match(id)) item(short(id), id, 'module', 'mono');
        }
    } else {
        title('변경 이력');
        for (const entry of state.history.entries.toReversed()) {
            const text = `r${entry.revision} · ${label(entry.action)}`;
            list.append(button(text, () => modal(text, el('p', '', profile(entry.profile)),
                el('pre', '', JSON.stringify(entry, null, 2))), 'history', 'item ghost'));
        }
    }
    if (filter && !list.querySelector('button')) list.append(el('p', '', '검색 결과가 없습니다.'));
}

function drawInspector() {
    const entity = state?.scene.entities.find(node => node.id === selected);
    const available = tab === 'scene' ? !!entity : tab === 'modules' && selectedModule;
    if (!available) showInspector = false;
    $('settings').setAttribute('aria-selected', !showInspector);
    $('selection').setAttribute('aria-selected', showInspector);
    $('selection').disabled = !available;
    if (!showInspector) wizard(state ?? workspace, submit);
    else if (tab === 'scene') entityPanel(state, entity, submit);
    else modulePanel(state, selectedModule);
    document.querySelector('aside').scrollTop = 0;
}

function drawStage(requestFrame) {
    const { scene: authored, preview } = state ?? workspace;
    showFrame = !!requestFrame && !!preview;
    $('frame').hidden = !showFrame;
    $('viewport').hidden = showFrame;
    $('rendered').disabled = !preview;
    $('rendered').title = preview ? '최근 DX12 캡처' : '빌드 후 캡처하세요.';
    $('schematic').classList.toggle('pressed', !showFrame);
    $('rendered').classList.toggle('pressed', showFrame);
    if (showFrame) {
        $('frame').src = preview.url;
        $('viewLabel').textContent = `DX12 · r${preview.revision} · ${preview.tick}틱`;
        $('viewMeta').textContent = preview.adapter;
    } else {
        scene.show(authored.entities, tab === 'scene' ? selected : null, true);
        $('viewportHint').textContent = selected && tab === 'scene'
            ? '핸들로 이동 · Shift로 0.5 단위 맞춤' : '드래그로 회전 · 휠로 확대';
        $('viewLabel').textContent = `장면 구조 · 객체 ${authored.entities.length}개`;
        $('viewMeta').textContent = state ? state.preset : '30 × 30 m';
    }
}

async function start() {
    lock(true);
    try {
        workspace = await api('workspace');
        const project = sessionStorage.getItem('project');
        const job = sessionStorage.getItem('job') ?? workspace.active;
        await load(!job && workspace.projects.includes(project) ? project : null);
        if (job) await watch(job);
        else status('로컬 엔진에 연결됨');
    } catch (error) {
        sessionStorage.removeItem('job');
        warn(error);
        status('연결을 확인하고 새로고침하세요.');
    } finally { lock(false); }
}

$('projects').onclick = projects;
$('refresh').onclick = () => open(state.project);
for (const op of ['undo', 'redo', 'play', 'build', 'capture']) $(op).onclick = () => submit(op);
$('assistant').onsubmit = event => {
    event.preventDefault();
    if ($('prompt').value.trim()) submit('ask', { prompt: $('prompt').value.trim() });
};
$('prompt').onkeydown = e => {
    if (e.ctrlKey && e.key === 'Enter' && !e.isComposing) $('assistant').requestSubmit();
};
$('notice').querySelector('button').onclick = () => { $('notice').hidden = true; };
$('close').onclick = () => $('dialog').close();
$('settings').onclick = () => { showInspector = false; drawInspector(); };
$('selection').onclick = () => { showInspector = true; drawInspector(); };
$('search').oninput = drawList;
for (const node of $('tabs').children) node.onclick = () => switchTab(node.dataset.tab);
$('add').onclick = () => submit('scene', { field: 'create', value: [0, 0, 0.5] });
$('fit').onclick = () => scene.fit();
$('top').onclick = () => scene.fit(true);
$('less').onclick = () => scene.magnify(0.8);
$('more').onclick = () => scene.magnify(1.25);
$('rendered').onclick = () => drawStage(true);
$('schematic').onclick = () => drawStage(false);
$('expand').onclick = () => {
    const expanded = $('workarea').classList.toggle('expanded');
    $('expand').title = expanded ? '화면 축소' : '화면 확대';
};
$('frame').onerror = () => {
    if (!showFrame) return;
    state.preview = null;
    drawStage(false);
    warn({ code: 'E_CAPTURE', message: '캡처가 만료되었습니다. 다시 캡처하세요.' });
};
document.addEventListener('keydown', event => {
    if (busy || $('dialog').open || event.target.matches('input, textarea, select')) return;
    if (event.key === 'Escape') $('workarea').classList.remove('expanded');
    if (state && event.ctrlKey && ['z','y'].includes(event.key.toLowerCase())) {
        event.preventDefault();
        $(event.key.toLowerCase() === 'z' && !event.shiftKey ? 'undo' : 'redo').click();
    }
});
start();
