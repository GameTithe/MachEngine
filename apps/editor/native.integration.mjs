import assert from 'node:assert/strict';
import { join, resolve } from 'node:path';
import test from 'node:test';
import { runCli } from './native.mjs';
import { client } from './test-client.mjs';

const cli = process.env.MAHA_EDITOR_CLI
    ? resolve(process.env.MAHA_EDITOR_CLI)
    : resolve(import.meta.dirname, '../../out/build/windows-build-test/Debug/maha.exe');

test('the editor and native CLI agree on creation, bindings, scene and profile plans', async t => {
    const project = 'Arena';
    const preset = 'action.third_person.toon';
    const api = await client(t, { cli, software: process.env.MAHA_EDITOR_WARP === '1' });
    const path = join(api.workspace, project);
    const inspect = () => api.post('project', { project });
    async function command(op, args) {
        const job = await api.run(op, { project, revision: 0, ...args });
        assert.equal(job.error, undefined, JSON.stringify(job.error));
        return job;
    }
    const workspace = await api.post('workspace');
    assert.equal(workspace.presets.length, 6);
    await command('create', { preset });
    const initial = await inspect();
    const direct = join(api.workspace, 'FromCLI');
    await runCli(cli, ['project', 'create', direct, '--preset', preset, '--target', 'windows-x64']);
    const { result: reference } = await runCli(cli, ['project', 'inspect', '--project', direct]);
    // IDs, folder names and the hashes that include them differ across project creations.
    for (const key of ['preset', 'bindings', 'settings', 'parameters', 'scene']) {
        assert.deepEqual(initial[key], reference[key]);
    }
    for (const key of ['modules', 'activation_order', 'bindings']) {
        assert.deepEqual(initial.lock[key], reference.lock[key]);
    }
    const target = 'action.top_down.pbr';
    const profile = await command('plan', { preset: target, damage: 15 });
    const directPlan = await runCli(cli, ['profile', 'plan', '--project', path, '--preset', target,
        '--set', 'combat.rules.damage=15']);
    assert.deepEqual(profile.plan, directPlan.result);
    assert.equal(profile.plan.binding_changes.length, 4);
    const entity = initial.scene.entities.find(item => item.id.endsWith('0110'));
    const value = [1, 4.2, 1.15];
    const scene = await command('scene', { entity: entity.id, field: 'translation', value });
    const directScene = await runCli(cli, ['scene', 'plan', '--project', path, '--entity', entity.id,
        '--field', 'translation', '--value', JSON.stringify(value)]);
    assert.deepEqual(scene.plan, directScene.result);
    assert.deepEqual((await inspect()).scene, initial.scene);
    if (process.env.MAHA_EDITOR_RENDER !== '1') return;

    await t.test('apply, capture, reject stale plan and undo a scene edit with a real DX12 Player', async () => {
        const edit = await command('apply', { source: scene.id });
        const changed = await inspect();
        assert.equal(changed.revision, 1);
        assert.equal(changed.history.can_undo, true);
        assert.deepEqual(changed.scene.entities.find(item => item.id === entity.id).components.transform.translation, value);
        assert.equal(changed.preview.build, changed.build);
        const response = await fetch(api.url + edit.preview.url);
        assert.equal(response.headers.get('content-type'), 'image/bmp');
        const bytes = Buffer.from(await response.arrayBuffer());
        assert.equal(bytes.toString('ascii', 0, 2), 'BM');
        assert.equal(bytes.readUInt32LE(2), bytes.length);
        assert.equal((await api.run('apply', { project, revision: 0, source: profile.id })).error.code, 'E_STALE_REVISION');
        const undo = await command('undo', { revision: 1 });
        const restored = await command('apply', { revision: 1, source: undo.id });
        assert.equal(restored.preview.revision, 2);
        const current = await inspect();
        assert.equal(current.history.can_redo, true);
        assert.deepEqual(current.scene, initial.scene);
        assert.equal((await command('redo', { revision: 2 })).plan.history_action, 'redo');
        t.diagnostic('DX12 · ' + restored.preview.adapter + ' · ' + bytes.length + ' B · r0 → r1 → r2');
    });
});
