import { spawn } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { join, resolve } from 'node:path';
import { parseArgs } from 'node:util';
import { createStudio, diagnostic, EditorError, runCli } from './native.mjs';

const root = resolve(import.meta.dirname, '../..');
const assets = new Map([
    ['/', 'text/html'], ['/theme.css', 'text/css'], ['/brand.svg', 'image/svg+xml'],
    ['/workspace.mjs', 'text/javascript'], ['/scene.mjs', 'text/javascript'], ['/controls.mjs', 'text/javascript'],
]);

async function bodyOf(request) {
    let bytes = 0;
    const parts = [];
    for await (const part of request) {
        bytes += part.length;
        if (bytes > 32768) throw new EditorError('E_SIZE', '요청이 너무 깁니다.', 413);
        parts.push(part);
    }
    try {
        const data = JSON.parse(Buffer.concat(parts).toString('utf8'));
        if (data && typeof data === 'object' && !Array.isArray(data)) return data;
    } catch { /* Report malformed and unsupported payloads alike. */ }
    throw new EditorError('E_BODY', '요청 형식을 확인하세요.');
}

export async function startEditor({
    workspace = join(root, 'out', 'projects'),
    cli = join(root, 'out', 'build', 'windows-build-test', 'Debug', 'maha.exe'),
    run = args => runCli(cli, args), port = 0, software = false,
} = {}) {
    const studio = await createStudio({ workspace, seed: join(root, 'presets/arena/arena.scene.json'), software, run });
    const token = randomUUID();
    const host = '127.0.0.1';
    const server = createServer(async (req, res) => {
        const address = host + ':' + server.address().port;
        const send = (data, status = 200, type = 'application/json') => {
            res.writeHead(status, {
                'Content-Type': type + (type.startsWith('image/') ? '' : '; charset=utf-8'),
                'Cache-Control': 'no-store',
                'X-Content-Type-Options': 'nosniff',
                'Content-Security-Policy': "default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'none'",
                'Cross-Origin-Resource-Policy': 'same-origin',
                'Referrer-Policy': 'no-referrer',
            });
            res.end(type === 'application/json' ? JSON.stringify(data) : data);
        };
        try {
            if (req.headers.host !== address) throw new EditorError('E_HOST', '로컬 주소를 사용하세요.', 403);
            if (req.method === 'GET') {
                const frame = studio.image(req.url);
                if (frame) return send(frame, 200, 'image/bmp');
                if (assets.has(req.url)) {
                    const file = req.url === '/' ? 'index.html' : req.url.slice(1);
                    const data = await readFile(join(import.meta.dirname, 'public', file), 'utf8');
                    return send(data.replace('EDITOR_TOKEN', token), 200, assets.get(req.url));
                }
            }
            if (req.method === 'POST') {
                if (req.headers.origin !== 'http://' + address || req.headers['x-editor-token'] !== token
                    || req.headers['content-type'] !== 'application/json') {
                    throw new EditorError('E_ORIGIN', '로컬 편집기를 새로고침하세요.', 403);
                }
                const body = await bodyOf(req);
                switch (req.url) {
                case '/api/workspace': return send(await studio.browse());
                case '/api/project': return send(await studio.inspect(body.project));
                case '/api/submit': return send(studio.submit(body), 202);
                case '/api/job': return send(studio.status(body.id));
                }
            }
            throw new EditorError('E_ROUTE', '지원하지 않는 요청입니다.', 404);
        } catch (error) {
            send({ error: diagnostic(error) }, error.status ?? 500);
        }
    });
    await new Promise((done, reject) => {
        server.once('error', reject);
        server.listen(port, host, done);
    });
    return { server, url: 'http://' + host + ':' + server.address().port };
}

if (import.meta.main) {
    const { values } = parseArgs({ options: {
        workspace: { type: 'string' }, cli: { type: 'string' }, port: { type: 'string' },
        open: { type: 'boolean' }, 'software-dx12': { type: 'boolean' },
    } });
    const editor = await startEditor({
        workspace: values.workspace && resolve(values.workspace), cli: values.cli && resolve(values.cli),
        port: Number(values.port ?? 0), software: values['software-dx12'],
    });
    console.log('MachEngine 편집기', editor.url);
    if (values.open) {
        spawn('explorer.exe', [editor.url], { windowsHide: true, stdio: 'ignore' }).unref();
    }
}
