import { execFile } from 'node:child_process';
import { createHash, randomUUID } from 'node:crypto';
import { lstat, mkdir, readFile, readdir, realpath, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';

export class EditorError extends Error {
    constructor(code, message, status = 400) {
        super(message);
        this.code = code;
        this.status = status;
    }
}

function check(condition, message, code = 'E_ARGUMENT') {
    if (!condition) throw new EditorError(code, message);
}

export function diagnostic(error) {
    if (error instanceof EditorError) return { code: error.code, message: error.message };
    console.error(error);
    return { code: 'E_EDITOR', message: '작업을 완료하지 못했습니다. 편집기 터미널을 확인하세요.' };
}

export function runCli(exe, args) {
    return new Promise((resolve, reject) => {
        execFile(exe, [...args, '--json'], { windowsHide: true, maxBuffer: 8 * 1024 * 1024 },
            (error, stdout) => {
                if (error?.code === 'ENOENT') {
                    reject(new EditorError('E_ENV', 'maha.exe가 없습니다. 엔진을 빌드하거나 --cli로 경로를 지정하세요.'));
                    return;
                }
                try {
                    const reply = JSON.parse(stdout);
                    if (error || reply.status !== 'succeeded') {
                        const detail = reply.diagnostics?.[0];
                        reject(new EditorError(detail?.code ?? 'E_COMMAND', detail?.message ?? '명령이 실패했습니다.'));
                        return;
                    }
                    resolve({ result: reply.result });
                } catch {
                    reject(new EditorError('E_PROTOCOL', '엔진의 JSON 응답을 읽을 수 없습니다.'));
                }
            });
    });
}

function validName(name) {
    return typeof name === 'string' && /^[\p{L}\p{N}][\p{L}\p{N} _.-]{0,47}$/u.test(name)
        && !/[. ]$/.test(name)
        && !/^(?:aux|nul|con|prn|com[0-9¹²³]|lpt[0-9¹²³])(?:\.|$)/i.test(name);
}

async function stat(path) {
    try {
        return await lstat(path);
    } catch (error) {
        if (error.code !== 'ENOENT') throw error;
    }
}

async function readJson(path) {
    check((await stat(path))?.isFile(), '프로젝트 파일이 없거나 링크입니다.', 'E_PROJECT');
    return JSON.parse(await readFile(path, 'utf8'));
}

async function projectPath(root, name, creating = false) {
    check(validName(name), '프로젝트 이름은 문자나 숫자로 시작하는 48자 이내의 폴더명이어야 합니다.');
    const path = join(root, name);
    const folder = await stat(path);
    if (creating) {
        check(!folder, '같은 이름의 폴더가 이미 있습니다.', 'E_PROJECT_EXISTS');
    } else {
        check(folder?.isDirectory() && !folder.isSymbolicLink(), '작업 공간에서 프로젝트를 찾지 못했습니다.', 'E_PROJECT');
        for (const child of ['project.maha.json', 'primitive.scene.json', 'modules.lock.json', '.maha', 'assets', 'scenes']) {
            check(!(await stat(join(path, child)))?.isSymbolicLink(), '링크된 프로젝트는 열 수 없습니다.', 'E_PROJECT');
        }
    }
    return path;
}

function sceneCommand(scene, input, job) {
    const { entity, field, value } = input;
    const selected = scene.entities.find(item => item.id === entity);
    const dimensions = { translation: 3, scale: 3, rotation: 4, color: 4, create: 3 };
    check(selected || field === 'create', '장면에서 객체를 먼저 선택하세요.');
    if (field === 'parent') {
        check(value === null || scene.entities.some(item => item.id === value), '부모 객체가 없습니다.');
    } else if (field === 'delete') {
        check(value === true, '삭제할 객체를 확인하세요.');
    } else {
        check(typeof field === 'string' && Object.hasOwn(dimensions, field) && Array.isArray(value)
            && value.length === dimensions[field] && value.every(Number.isFinite), '속성 값을 확인하세요.');
    }
    const id = field === 'create' ? randomUUID() : selected.id;
    const before = field === 'parent' ? selected.parent : field === 'color'
        ? selected.components.mesh_renderer?.color : selected?.components.transform[field];
    job.change = { id, field, before, value };
    return ['scene', 'plan', '--entity', id, '--field', field, '--value', JSON.stringify(value)];
}

const operations = ['create', 'plan', 'scene', 'undo', 'redo', 'apply', 'ask', 'build', 'capture', 'play'];

export async function createStudio({ workspace, seed, software = false, run }) {
    await mkdir(workspace, { recursive: true });
    const root = await realpath(workspace);
    const jobs = new Map();
    let current;
    let frame;

    async function browse() {
        const { result } = await run(['project', 'inspect']);
        const projects = [];
        for (const entry of await readdir(root, { withFileTypes: true })) {
            if (entry.isDirectory() && validName(entry.name)
                && (await stat(join(root, entry.name, 'project.maha.json')))?.isFile()) {
                projects.push(entry.name);
            }
        }
        return { ...result, projects: projects.sort(), workspace: root, software, scene: await readJson(seed),
            active: current?.id };
    }

    async function inspect(project) {
        const path = await projectPath(root, project);
        const { result } = await run(['project', 'inspect', '--project', path]);
        check(result.presets.some(preset => preset.id === result.preset), '액션 프리셋 프로젝트를 선택하세요.', 'E_PROFILE');
        const build = result.build?.engine_build_id ?? null;
        const sceneKey = createHash('sha256').update(JSON.stringify(result.scene)).digest('hex');
        const preview = frame?.info.project === project && frame.info.revision === result.revision
            && frame.info.build === build && frame.info.input === result.lock.input_sha256
            && frame.info.sceneKey === sceneKey ? frame.info : null;
        return { ...result, project, build, sceneKey, preview };
    }

    async function capture(job, path) {
        job.stage = 'DX12 프레임을 캡처하는 중';
        const file = join(root, '.frame-' + job.id + '.bmp');
        try {
            const { result } = await run(['run', '--project', path, '--headless', '--ticks', '2',
                '--capture', file, ...(software ? ['--software-dx12'] : [])]);
            const data = await readFile(file);
            const state = await inspect(job.project);
            const expected = job.committed ?? job.revision ?? 0;
            check(result.capture_tick === 2 && result.gpu?.errors === 0 && result.revision === state.revision
                && state.revision === expected && state.build && result.engine_build_id === state.build
                && data.length > 54 && data.toString('ascii', 0, 2) === 'BM',
                '현재 리비전의 프레임을 검증하지 못했습니다.', 'E_CAPTURE');
            const info = { url: '/frames/' + job.id + '.bmp', build: result.engine_build_id,
                project: job.project, revision: state.revision, input: state.lock.input_sha256,
                sceneKey: state.sceneKey, adapter: result.gpu.adapter, tick: result.capture_tick };
            frame = { data, info };
            job.preview = info;
        } finally {
            await rm(file, { force: true });
        }
    }

    async function perform(record, input) {
        const { job } = record;
        const { op, project, revision } = job;
        const path = await projectPath(root, project, op === 'create');
        const target = ['--project', path];
        const warp = software ? ['--software-dx12'] : [];
        const state = op === 'create' ? (await run(['project', 'inspect'])).result : await inspect(project);
        check(op === 'create' || revision === state.revision,
            '프로젝트가 바뀌었습니다. 새로고침 후 다시 시도하세요.', 'E_STALE_REVISION');
        if (op === 'create' || op === 'plan') {
            check(state.presets.some(item => item.id === input.preset), '지원하는 프리셋을 선택하세요.', 'E_PROFILE');
        }

        if (op === 'create') {
            job.stage = '프로젝트와 시작 장면을 만드는 중';
            await run(['project', 'create', path, '--preset', input.preset, '--target', 'windows-x64']);
            job.created = true;
            if (!input.build) return;
        }

        if (op === 'plan' || op === 'scene' || op === 'undo' || op === 'redo') {
            job.stage = '변경 영향과 모듈 의존성을 확인하는 중';
            const args = op === 'scene' ? sceneCommand(state.scene, input, job)
                : op === 'plan' ? ['profile', 'plan'] : ['history', op];
            if (op === 'plan') {
                const { min, max, value } = state.parameters.damage;
                check(Number.isSafeInteger(input.damage) && input.damage >= min && input.damage <= max,
                    `피해량은 ${min}에서 ${max} 사이의 정수여야 합니다.`);
                if (input.preset !== state.preset) args.push('--preset', input.preset);
                if (input.damage !== value) args.push('--set', 'combat.rules.damage=' + input.damage);
                check(args.length > 2, '변경할 설정을 먼저 선택하세요.');
            }
            // Native plan hashes preserve numeric types and must not round-trip through JS.
            const file = join(root, '.plan-' + job.id + '.json');
            try {
                const { result } = await run([...args, ...target, '--output-plan', file]);
                check(result.status === 'ready' && result.base_revision === revision,
                    '계획이 유효하지 않습니다. 새로고침 후 다시 시도하세요.', 'E_STALE_REVISION');
                record.plan = await readFile(file);
                job.plan = result;
            } finally {
                await rm(file, { force: true });
            }
            return;
        }

        if (op === 'apply') {
            const saved = jobs.get(input.source);
            check(saved?.plan && saved.job.project === project && saved.job.revision === revision,
                '계획이 없거나 만료되었습니다. 변경을 다시 검토하세요.', 'E_PLAN');
            job.stage = '후보를 빌드하고 두 프레임을 검증하는 중';
            const file = join(root, '.apply-' + job.id + '.json');
            try {
                await writeFile(file, saved.plan, { flag: 'wx' });
                const { result } = await run(['change', 'apply', ...target, '--plan', file,
                    '--expected-revision', String(revision), '--request-id', saved.job.id, ...warp]);
                job.committed = result.revision;
                job.change = saved.job.change;
            } finally {
                await rm(file, { force: true });
            }
        }
        if (op === 'ask') {
            const prompt = input.prompt;
            check(typeof prompt === 'string' && prompt.trim() && !prompt.startsWith('--')
                && !prompt.includes('\0') && prompt.length <= 4096, '요청을 4,096자 이내로 입력하세요.');
            job.stage = 'Codex가 변경을 제안하고 엔진이 후보를 검증하는 중';
            const { result } = await run(['ask', prompt, ...target, '--request-id', job.id,
                '--expected-revision', String(revision), ...warp]);
            job.committed = result.revision;
            job.usage = result.provider?.usage;
            job.journal = result.journal;
        }
        if (op === 'create' || op === 'build') {
            job.stage = '네이티브 플레이어 빌드 중 · 처음에는 몇 분 걸릴 수 있습니다';
            await run(['build', ...target]);
            job.built = true;
        }
        if (op === 'play') {
            check(!software, '플레이하려면 하드웨어 DX12가 필요합니다.');
            job.stage = '네이티브 플레이어 실행 중 · 게임 창을 닫으면 편집을 계속합니다';
            await run(['run', ...target]);
            return;
        }
        await capture(job, path);
    }

    function submit(input) {
        if (current) throw new EditorError('E_BUSY', '진행 중인 작업이 있습니다.', 409);
        check(operations.includes(input.op) && validName(input.project), '작업 또는 프로젝트 이름을 확인하세요.');
        check(input.op === 'create' || Number.isSafeInteger(input.revision) && input.revision >= 0,
            '현재 리비전을 입력하세요.');
        const job = { id: randomUUID(), project: input.project, op: input.op,
            revision: input.op === 'create' ? 0 : input.revision, stage: '프로젝트를 확인하는 중', started: Date.now() };
        const record = { job };
        current = job;
        if (jobs.size === 32) jobs.delete(jobs.keys().next().value);
        jobs.set(job.id, record);
        perform(record, input).catch(error => { job.error = diagnostic(error); }).finally(() => {
            job.finished = Date.now();
            current = null;
        });
        return { id: job.id };
    }

    function status(id) {
        const job = jobs.get(id)?.job;
        if (!job) throw new EditorError('E_JOB', '작업 내역이 만료되었습니다.', 404);
        return job;
    }

    return { browse, inspect, submit, status, image: url => frame?.info.url === url ? frame.data : null };
}
