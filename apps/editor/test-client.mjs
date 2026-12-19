import assert from 'node:assert/strict';
import { mkdir, mkdtemp, realpath, rm } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import { setTimeout } from 'node:timers/promises';
import { startEditor } from './server.mjs';

export async function client(t, options = {}) {
    const output = join(import.meta.dirname, '../../out/editor-tests');
    await mkdir(output, { recursive: true });
    const base = await realpath(output);
    const workspace = await mkdtemp(join(base, 'run-'));
    const { url, server } = await startEditor({ ...options, workspace });
    t.after(async () => {
        server.close();
        assert.equal(dirname(await realpath(workspace)), base);
        await rm(workspace, { recursive: true, force: true });
    });
    const home = await fetch(url);
    assert.equal(home.status, 200);
    const token = (await home.text()).match(/name="editor-token" content="([^"]+)"/)?.[1];
    assert.match(token, /^[\da-f-]{36}$/);
    const headers = { origin: url, 'content-type': 'application/json', 'x-editor-token': token };
    const request = (endpoint, body = {}, override = {}) => fetch(url + '/api/' + endpoint, {
        method: 'POST', headers: { ...headers, ...override }, body: JSON.stringify(body),
    });
    async function post(endpoint, body = {}) {
        const response = await request(endpoint, body);
        const data = await response.json();
        assert.ok(response.ok, JSON.stringify(data.error));
        return data;
    }
    async function wait(id) {
        const deadline = Date.now() + 900_000;
        let interval = 10;
        for (;;) {
            const job = await post('job', { id });
            if (job.finished) return job;
            assert.ok(Date.now() < deadline, 'job timed out');
            await setTimeout(interval);
            interval = Math.min(500, interval * 2);
        }
    }
    async function run(op, args) {
        const { id } = await post('submit', { op, ...args });
        return wait(id);
    }
    return { url, workspace, request, post, run, wait };
}
