import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { randomUUID, createHash } from 'node:crypto';
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, symlinkSync, unlinkSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

const cli = resolve(process.argv[2]);
const root = mkdtempSync(join(process.cwd(), 'authoring-'));
const project = join(root, '편집 프로젝트');
const profile = 'action.third_person.toon';
const file = name => join(project, name);
const json = path => JSON.parse(readFileSync(path, 'utf8'));
const digest = path => createHash('sha256').update(readFileSync(path)).digest('hex');
const entity = (scene, id) => scene.entities.find(item => item.id === id);

function invoke(expected, ...args) {
  const { status, stdout, stderr, error } = spawnSync(cli, [...args, '--json'], {
    encoding: 'utf8', windowsHide: true, maxBuffer: 8 << 20,
  });
  if (error) throw error;
  const reply = JSON.parse(stdout);
  assert.equal(status, expected ? 1 : 0, JSON.stringify({ args, stderr, diagnostics: reply.diagnostics }));
  if (expected) {
    const code = reply.diagnostics[0].code;
    if (expected !== true) assert.equal(code, expected);
    return;
  }
  return reply.result;
}

const command = (...args) => invoke(false, ...args, '--project', project);
const inspect = () => command('project', 'inspect');
const edit = (id, field, value) => ['scene', 'plan', '--entity', id, '--field', field, '--value', JSON.stringify(value)];
const fail = (code, ...args) => invoke(code, ...args, '--project', project);
const pathOf = plan => file('scenes/' + plan.candidate.settings.scene_snapshot.sha256 + '.scene.json');
const cube = randomUUID();
const wall = '73000000-0000-4000-8000-000000000110';
const mesh = '73000000-0000-4000-8000-000000000111';

const catalog = invoke(false, 'project', 'inspect');
assert.equal(catalog.presets.length, 6);
assert.deepEqual(catalog.unavailable, []);
invoke(false, 'project', 'create', project, '--preset', profile);
const original = inspect();
assert.equal(original.revision, 0);
assert.equal(original.build, null);
assert.equal(original.parameters.damage.value, 10);
assert.equal(original.history.can_undo, false);
assert.deepEqual(original.bindings, catalog.presets.find(p => p.id === profile).bindings);
assert.deepEqual(original.lock, command('project', 'validate'));
const source = file('primitive.scene.json');
const initialHash = digest(source);
const originalProject = digest(file('project.maha.json'));
const combined = command('profile', 'plan', '--preset', 'action.top_down.pbr', '--set', 'combat.rules.damage=18');
assert.equal(combined.candidate.settings.combat.rules.damage, 18);
assert.equal(combined.candidate.bindings['aim.player'], 'maha.aim.cursor_ground');
assert.equal(combined.candidate.bindings['render.style'], 'maha.render.pbr');
assert.equal(combined.base_scene_sha256, initialHash);
fail('E_ARGUMENT', 'profile', 'plan', '--set', 'combat.rules.damage=10001');
fail('E_ARGUMENT', 'profile', 'plan', '--preset', profile, '--candidate', file('project.maha.json'));
fail('E_HISTORY_EMPTY', 'history', 'undo');
fail('E_PARENT_CYCLE', ...edit(wall, 'parent', mesh));
fail('E_ENTITY_REFERENCED', ...edit(wall, 'delete', true));
fail('E_ENTITY', ...edit(cube, 'color', [1,1,1,1]));
fail('E_DUPLICATE', ...edit(mesh, 'create', [0,0,0]));
fail(true, ...edit(mesh, 'rotation', [0,0,0,0]));
fail(true, ...edit(mesh, 'scale', [-1,1,1]));
fail(true, ...edit(mesh, 'color', [0,0]));
fail(true, ...edit(mesh, 'translation', [0,1]));
fail('E_ENTITY_NAME', ...edit(mesh, 'name', '  '));
fail('E_ENTITY_NAME', ...edit(mesh, 'name', 'a'.repeat(81)));
fail('E_ENTITY_NAME', ...edit(mesh, 'name', 'a\nb'));
const outside = join(root, 'outside');
mkdirSync(outside);
symlinkSync(outside, file('scenes'), 'junction');
fail('E_SCENE_IO', ...edit(mesh, 'name', 'redirected'));
assert.deepEqual(readdirSync(outside), []);
unlinkSync(file('scenes'));
const renamed = json(pathOf(command(...edit(mesh, 'name', '푸른 벽'))));
assert.equal(entity(renamed, mesh).name, '푸른 벽');
const actor = original.settings.combat.actors[0].id;
const copy = entity(json(pathOf(command(...edit(actor, 'duplicate', cube)))), cube);
assert.deepEqual(Object.keys(copy.components).sort(), ['mesh_renderer', 'transform']);
assert.equal(copy.components.transform.translation[0], entity(original.scene, actor).components.transform.translation[0] + 1.5);
const detached = json(pathOf(command(...edit(mesh, 'parent', null))));
assert.deepEqual(entity(detached, mesh).components.transform.translation,
  entity(original.scene, wall).components.transform.translation);
const preview = join(root, 'create.json');
const create = command(...edit(cube, 'create', [1,2,3]), '--output-plan', preview);
assert.deepEqual(create, json(preview));
assert.equal(digest(pathOf(create)), create.candidate.settings.scene_snapshot.sha256);
assert.deepEqual(entity(json(pathOf(create)), cube).components.transform.translation, [1,2,3]);
fail('E_PLAN_EXISTS', ...edit(cube, 'create', [0,0,0]), '--output-plan', preview);
assert.deepEqual(create, json(preview));
const bytes = readFileSync(pathOf(create));
writeFileSync(pathOf(create), '{}');
fail('E_SCENE_HASH', ...edit(cube, 'create', [1,2,3]));
assert.equal(readFileSync(pathOf(create), 'utf8'), '{}');
fail('E_SCENE_HASH', 'change', 'apply', '--plan', preview, '--request-id', 'corrupt');
writeFileSync(pathOf(create), bytes);
assert.equal(digest(source), initialHash);
assert.equal(digest(file('project.maha.json')), originalProject);
assert.equal(inspect().revision, 0);
// A nonuniformly scaled, rotated visual parent cannot preserve every child's world TRS.
const child = randomUUID();
const sample = structuredClone(original.scene);
const visible = entity(sample, mesh);
const extra = structuredClone(visible);
extra.id = child;
extra.parent = null;
extra.components.transform.translation = [1, 2, 3];
sample.entities.push(extra);
const transform = visible.components.transform;
transform.rotation = [0, 0, Math.sin(Math.PI / 8), Math.cos(Math.PI / 8)];
const sourceBytes = readFileSync(source);
try {
  writeFileSync(source, JSON.stringify(sample));
  fail('E_TRANSFORM', ...edit(child, 'parent', mesh));
  fail('E_PLAN_CHANGED', 'change', 'apply', '--plan', preview, '--request-id', 'scene-drift');
  transform.scale = [2, 2, 2];
  writeFileSync(source, JSON.stringify(sample));
  const rotated = json(pathOf(command(...edit(child, 'parent', mesh))));
  const pose = entity(rotated, child).components.transform;
  const [dx,dy,dz] = pose.translation;
  const center = entity(sample, wall).components.transform.translation;
  const world = [Math.SQRT2 * (dx - dy), Math.SQRT2 * (dx + dy), 2 * dz];
  world.forEach((n,i) => assert.ok(Math.abs(n + center[i] - (i + 1)) < 1e-8));
  assert.ok(Math.abs(pose.rotation[2] + transform.rotation[2]) < 1e-8);
  pose.scale.forEach((s,i) => assert.ok(Math.abs(2*s - extra.components.transform.scale[i]) < 1e-8));
} finally {
  writeFileSync(source, sourceBytes);
}
console.log('Authoring checks passed', root);

if (process.argv.includes('--play')) {
  const apply = (name, path) => command('change', 'apply', '--plan', path, '--request-id', name,
    ...(process.argv.includes('--software-dx12') ? ['--software-dx12'] : []));
  function commit(name, ...args) {
    const path = join(root, name + '.json');
    const plan = command(...args, '--output-plan', path);
    const result = apply(name, path);
    assert.equal(result.revision, plan.base_revision + 1);
    assert.equal(result.player.gpu.errors, 0);
    assert.equal(result.player.revision, result.revision);
    assert.equal(result.player.build_id, result.build.build_id);
    assert.deepEqual(apply(name, path), result);
    console.log(name, result.revision, result.build.build_id);
    const inspected = inspect();
    assert.equal(inspected.build.build_id, result.build.build_id);
    return inspected;
  }
  const created = apply('create', preview);
  assert.equal(created.revision, 1);
  const color = [0.75,0.125,0.5,1];
  const painted = commit('paint', ...edit(cube, 'color', color));
  assert.deepEqual(entity(painted.scene, cube).components.mesh_renderer.color, color);
  const parented = commit('parent', ...edit(cube, 'parent', wall));
  const item = entity(parented.scene, cube);
  assert.equal(item.parent, wall);
  const offset = entity(parented.scene, wall).components.transform.translation;
  item.components.transform.translation.forEach((x,i) => assert.ok(Math.abs(x + offset[i] - (i + 1)) < 1e-8));
  const deleted = commit('delete', ...edit(cube, 'delete', true));
  assert.equal(entity(deleted.scene, cube), undefined);
  const undone = commit('undo', 'history', 'undo');
  assert.deepEqual(undone.scene, parented.scene);
  const redone = commit('redo', 'history', 'redo');
  assert.deepEqual(redone.scene, deleted.scene);
  assert.equal(redone.history.can_redo, false);
  assert.equal(digest(source), initialHash);
  assert.equal(redone.revision, 6);
  console.log('Player edit, undo and redo passed');
}
