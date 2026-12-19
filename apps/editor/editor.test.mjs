import assert from 'node:assert/strict';
import { mkdir, readFile, symlink, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import test from 'node:test';
import { client } from './test-client.mjs';
import { localDelta, SceneView, worldTransforms } from './public/scene.mjs';

const project = '프로젝트 01';
const preset = 'action.third_person.toon';
const state = { project, revision: 0 };
const canonical = '{"status":"ready","base_revision":0,"example":1.0}\n';

async function simulated(t) {
    const calls = [];
    const data = { revision: 0, preset, presets: [{ id: preset }], scene: { entities: [] },
        lock: { input_sha256: 'input' }, parameters: { damage: { value: 10, min: 1, max: 10_000 } },
        build: { engine_build_id: 'binary' } };
    let applied;
    const run = async args => {
        calls.push(args);
        const option = name => args[args.indexOf(name) + 1];
        if (args[0] === 'project') return { result: data };
        if (args[1] === 'plan' || args[0] === 'history') {
            await writeFile(option('--output-plan'), canonical);
            return { result: JSON.parse(canonical) };
        }
        if (args[0] === 'run') {
            await writeFile(option('--capture'), Buffer.from('BM' + 'X'.repeat(56)));
            return { result: { revision: data.revision, capture_tick: 2, gpu: { errors: 0, adapter: 'WARP' },
                engine_build_id: 'binary' } };
        }
        if (args[0] === 'change') applied = await readFile(option('--plan'), 'utf8');
        if (args[0] === 'change' || args[0] === 'ask') {
            return { result: { revision: ++data.revision, provider: { usage: { input_tokens: 80, output_tokens: 42 } } } };
        }
        throw new Error('Unexpected command ' + args);
    };
    const api = await client(t, { run, software: true });
    const path = join(api.workspace, project);
    await mkdir(path);
    return { ...api, calls, path, data, applied: () => applied };
}

test('loopback requests need the matching origin, JSON and page token', async t => {
    const api = await simulated(t);
    for (const headers of [{ origin: 'https://other.invalid' }, { 'x-editor-token': 'wrong' }, { 'content-type': 'text/plain' }]) {
        const response = await api.request('workspace', {}, headers);
        assert.equal(response.status, 403);
    }
    assert.equal((await fetch(api.url + '/native.mjs')).status, 404);
    assert.equal((await fetch(api.url + '/frames/unknown.bmp')).status, 404);
    assert.equal(api.calls.length, 0);
    const manifest = await api.post('workspace');
    assert.equal(manifest.presets[0].id, preset);
});

test('paths, links, unknown operations and custom presets cannot escape the workspace', async t => {
    const api = await simulated(t);
    for (const project of ['..', '../outside', 'C:\\test', 'CON', 'a.', 'A/B', 'x:stream', 'LPT1.log']) {
        assert.equal((await api.request('submit', { project, op: 'create', preset })).status, 400);
    }
    assert.equal((await api.request('submit', { ...state, op: 'command' })).status, 400);
    const linked = join(api.workspace, 'Shortcut');
    await symlink(api.path, linked, 'junction');
    assert.equal((await api.request('project', { project: 'Shortcut' })).status, 400);
    await symlink(api.path, join(api.path, 'scenes'), 'junction');
    assert.equal((await api.request('project', { project })).status, 400);
    assert.equal(api.calls.length, 0);
    assert.equal((await api.run('create', { project: 'Other', preset: '../preset.json' })).error.code, 'E_PROFILE');
    assert.deepEqual(api.calls, [['project', 'inspect']]);
});

test('plans remain server-owned, reject stale edits and preserve canonical bytes', async t => {
    const api = await simulated(t);
    const args = { ...state, preset, damage: 15 };
    assert.equal((await api.run('plan', { ...args, revision: 2 })).error.code, 'E_STALE_REVISION');
    assert.equal((await api.run('plan', { ...args, damage: 0 })).error.code, 'E_ARGUMENT');
    assert.equal((await api.run('apply', { ...state, source: '../../tmp' })).error.code, 'E_PLAN');
    const plan = await api.run('plan', args);
    assert.equal(plan.plan.status, 'ready');
    const commit = await api.run('apply', { ...state, source: plan.id, plan: 'different' });
    assert.equal(commit.error, undefined);
    assert.equal(commit.committed, 1);
    assert.equal(api.applied(), canonical);
    assert.equal((await api.post('job', { id: commit.id })).committed, 1);
    const apply = api.calls.find(call => call[0] === 'change');
    assert.deepEqual(apply.slice(-5), ['--expected-revision', '0', '--request-id', plan.id, '--software-dx12']);
    const preview = (await api.post('project', { project })).preview;
    assert.equal((await fetch(api.url + preview.url)).headers.get('content-type'), 'image/bmp');
    api.data.scene.entities.push({ id: 'a' });
    assert.equal((await api.post('project', { project })).preview, null);
});

test('an AI prompt is a single argument, usage and request ID survive polling', async t => {
    const api = await simulated(t);
    assert.equal((await api.run('ask', { ...state, prompt: '--project' })).error.code, 'E_ARGUMENT');
    const prompt = '피해량을 20으로 설정하고 "요청 & 테스트"';
    const job = await api.run('ask', { ...state, prompt });
    assert.equal(job.error, undefined);
    assert.equal(job.usage.output_tokens, 42);
    assert.deepEqual(api.calls.find(call => call[0] === 'ask'), ['ask', prompt, '--project', api.path,
        '--request-id', job.id, '--expected-revision', '0', '--software-dx12']);
    assert.equal((await api.post('job', { id: job.id })).id, job.id);
    assert.equal(api.calls.filter(call => call[0] === 'ask').length, 1);
});

test('busy editor refuses a second writer and reports the active job after reconnect', async t => {
    const gate = Promise.withResolvers();
    const api = await client(t, { run: args => args.includes('--project') ? gate.promise : { result: {} } });
    await mkdir(join(api.workspace, project));
    const input = { op: 'capture', ...state };
    const { id } = await api.post('submit', input);
    assert.equal((await api.request('submit', input)).status, 409);
    assert.equal((await api.post('workspace')).active, id);
    gate.resolve({ result: { presets: [] } });
    assert.equal((await api.wait(id)).error.code, 'E_PROFILE');
});

test('dragging transforms world offsets into rotated, scaled local coordinates', () => {
    const rotation = [0,0,2,2];
    const root = { id: 'root', components: { transform: { translation: [0,0,1], scale: [2,3,1], rotation } } };
    const child = { id: 'child', parent: 'root', components: { transform: {
        translation: [1,1,0], scale: [1,1,1], rotation: [0,0,0,1] } } };
    const transforms = worldTransforms([child, root]);
    assert.deepEqual(transforms.get('child').origin.map(Math.round), [-3,2,1]);
    assert.deepEqual(localDelta(transforms.get('root'), [-3,2,0]).map(Math.round), [1,1,0]);
});

test('a drag is preview-only until release, then emits exactly one local edit', () => {
    const changes = [];
    const translation = [1,2,3];
    const view = Object.assign(Object.create(SceneView.prototype), {
        canvas: { setPointerCapture() {}, hasPointerCapture: () => true }, draw() {},
        enabled: true, pivot: [40,40], pitch: Math.PI/2, angle: 0, scale: 10, poses: new Map(),
        selected: 'cube', entities: [{ id: 'cube', components: { transform: { translation } } }],
        onChange: change => changes.push(change),
    });
    const start = { pointerId: 1, offsetX: 40, offsetY: 40 };
    const end = { pointerId: 1, offsetX: 61, offsetY: 29, shiftKey: true };
    view.start(start);
    view.move(end);
    view.cancel();
    view.finish(end);
    view.start(start);
    view.move({ ...end, offsetX: 50 });
    view.move(end);
    assert.deepEqual(changes, []);
    view.finish(end);
    view.finish(end);
    assert.deepEqual(translation, [1,2,3]);
    assert.deepEqual(changes, [{ entity: 'cube', field: 'translation', value: [3,3,3] }]);
});
