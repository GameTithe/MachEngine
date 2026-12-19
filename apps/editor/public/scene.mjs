// An orthographic view of authored transforms. Actual frames come from the DX12 Player.
const add = (a, b) => a.map((v, i) => v + b[i]);
const mul = (a, n) => a.map(v => v * n);
const dot = (a, b) => a.reduce((sum, v, i) => sum + v * b[i], 0);
const cross = ([a, b, c], [x, y, z]) => [b*z - c*y, c*x - a*z, a*y - b*x];
const unit = [[1,0,0], [0,1,0], [0,0,1]];
const identity = { origin: [0,0,0], axes: unit };
const offset = (pose, xyz) => xyz.reduce((v, n, i) => add(v, mul(pose.axes[i], n)), [0,0,0]);
const point = (pose, xyz) => add(pose.origin, offset(pose, xyz));

export function worldTransforms(entities) {
    const poses = new Map();
    const lookup = new Map(entities.map(item => [item.id, item]));
    function visit(id) {
        if (!id) return identity;
        if (poses.has(id)) return poses.get(id);
        const { components, parent } = lookup.get(id);
        const { translation, rotation, scale } = components.transform;
        const base = visit(parent);
        const length = Math.hypot(...rotation);
        const q = rotation.map(value => value / length);
        const rotate = v => {
            const t = mul(cross(q, v), 2);
            return add(add(v, mul(t, q[3])), cross(q, t));
        };
        const pose = { origin: point(base, translation),
            axes: unit.map((axis, i) => offset(base, mul(rotate(axis), scale[i]))) };
        poses.set(id, pose);
        return pose;
    }
    for (const item of entities) visit(item.id);
    return poses;
}

export function localDelta(parent = identity, delta) {
    const [x, y, z] = parent.axes;
    const det = dot(x, cross(y, z));
    if (Math.abs(det) < 1e-12) return null;
    return [cross(y,z), cross(z,x), cross(x,y)].map(axis => dot(delta, axis) / det);
}

const corners = [-0.5, 0.5].flatMap(z => [[-0.5,-0.5,z],[0.5,-0.5,z],[0.5,0.5,z],[-0.5,0.5,z]]);
const faces = [[0,3,2,1],[0,1,5,4],[1,2,6,5],[2,3,7,6],[3,0,4,7],[4,5,6,7]];
const swatch = (color, shade) => 'rgb(' + color.slice(0, 3).map(v => Math.round(255 * v * shade)).join(',') + ')';
const round = v => Math.round(v * 1000) / 1000;

export class SceneView {
    constructor(canvas, onSelect, onChange) {
        this.canvas = canvas;
        this.ctx = canvas.getContext('2d');
        this.onSelect = onSelect;
        this.onChange = onChange;
        this.entities = [];
        this.fit();
        new ResizeObserver(() => this.draw()).observe(canvas);
        canvas.onpointerdown = e => this.start(e);
        canvas.onpointermove = e => this.move(e);
        canvas.onpointerup = e => this.finish(e);
        canvas.onpointercancel = () => this.cancel();
        canvas.onlostpointercapture = () => this.cancel();
        canvas.onkeydown = e => { if (e.key === 'Escape') this.cancel(); };
        canvas.onwheel = e => {
            if (!this.enabled || e.ctrlKey) return;
            e.preventDefault();
            this.magnify(e.deltaY > 0 ? 0.88 : 1.14);
        };
    }

    show(entities, selected, enabled) {
        this.entities = entities;
        this.selected = selected;
        this.enabled = enabled;
        this.draw();
    }

    fit(top = false) {
        this.angle = top ? 0 : 0.63;
        this.pitch = top ? Math.PI / 2 : 0.64;
        this.zoom = 1;
        this.draw();
    }

    magnify(factor) {
        this.zoom = Math.min(5, Math.max(0.4, this.zoom * factor));
        this.draw();
    }

    draw() {
        const { canvas, ctx, angle, pitch } = this;
        const { clientWidth: w, clientHeight: h } = canvas;
        if (!w || !h) return;
        const ratio = Math.min(devicePixelRatio, 2);
        canvas.width = Math.floor(w * ratio);
        canvas.height = Math.floor(h * ratio);
        ctx.scale(ratio, ratio);
        const c = Math.cos(angle), s = Math.sin(angle), a = Math.cos(pitch), b = Math.sin(pitch);
        const span = (Math.abs(c) + Math.abs(s)) * 30;
        const scale = this.scale = this.zoom * Math.min(w / (span + 6), h / (span*b + 8));
        const project = ([x,y,z]) => [
            w/2 + scale * (c*x+s*y), h/2 + scale * ((s*x-c*y)*b - a*(z-0.85)),
            (s*x-c*y)*a + b*z,
        ];
        const line = (p, q, color, width = 1) => {
            ctx.beginPath();
            ctx.moveTo(p[0], p[1]);
            ctx.lineTo(q[0], q[1]);
            ctx.lineWidth = width;
            ctx.strokeStyle = color;
            ctx.stroke();
        };
        const polygon = points => {
            const path = new Path2D();
            for (const [x,y] of points) path.lineTo(x, y);
            path.closePath();
            return path;
        };
        const grid = (limit, z, alpha) => {
            for (let i = -limit; i <= limit; i++) {
                const ink = `rgba(156, 199, 215, ${alpha * (i % 5 === 0 ? 2.6 : 1)})`;
                line(project([i,-limit,z]), project([i,limit,z]), ink);
                line(project([-limit,i,z]), project([limit,i,z]), ink);
            }
        };
        grid(90, -0.75, 0.039);
        this.hits = [];
        const entities = this.entities.map(item => {
            if (item.id !== this.drag?.id) return item;
            const components = item.components;
            return { ...item, components: { ...components,
                transform: { ...components.transform, translation: this.drag.value } } };
        });
        const poses = this.poses = worldTransforms(entities);
        const meshes = [];
        for (const { id, parent, components } of entities) {
            if (!components.mesh_renderer) continue;
            const pose = poses.get(id);
            const vertices = corners.map(v => project(point(pose, v)));
            const center = project(pose.origin);
            const floor = Math.hypot(...pose.axes[0]) >= 25 && Math.hypot(...pose.axes[1]) >= 25;
            meshes.push({ id, parent, components, pose, vertices, center, floor });
        }
        meshes.sort((p, q) => +q.floor - +p.floor || p.center[2] - q.center[2]);
        for (const { id, parent, components, vertices, center, floor } of meshes) {
            const selected = id === this.selected || (parent && parent === this.selected);
            const color = components.mesh_renderer.color ?? [0.5,0.64,0.72];
            if (components.character_motor) {
                const [x, y] = center, r = Math.max(3, scale * 0.46);
                const ink = swatch(color, 1.2);
                const head = y - 1.45 * scale * a;
                ctx.beginPath();
                ctx.ellipse(x, y, 1.65*r, 1.65*r*b, 0, 0, 2*Math.PI);
                ctx.fillStyle = '#0005';
                ctx.fill();
                ctx.strokeStyle = selected ? '#e2ffb5' : ink;
                ctx.lineWidth = selected ? 3 : 1.5;
                ctx.stroke();
                ctx.lineCap = 'round';
                line([x,y-r*0.5], [x,head], swatch(color, 0.77), 2*r);
                line([x,head], [x,head-0.1], ink, 1.7*r);
                ctx.lineCap = 'butt';
                const hit = new Path2D();
                hit.rect(x-r*1.5, head-r, r*3, y-head+r*2);
                this.hits.push({ id, hit });
                continue;
            }
            const hit = new Path2D();
            for (const indices of faces) {
                const points = indices.map(i => vertices[i]);
                const [p,q,r] = points;
                if ((q[0]-p[0])*(r[1]-p[1]) - (q[1]-p[1])*(r[0]-p[0]) >= 0) continue;
                const path = polygon(points);
                const shade = indices[0] === 4 ? 1.08 : indices[0] % 2 === 0 ? 0.66 : 0.5;
                ctx.fillStyle = swatch(color, floor ? shade*0.76 : shade);
                ctx.fill(path);
                ctx.strokeStyle = selected ? '#bbf797' : '#e1f7ff33';
                ctx.lineWidth = selected ? 1.8 : 0.8;
                ctx.stroke(path);
                hit.addPath(path);
            }
            if (floor) grid(15, 0, 0.065);
            const owner = parent && entities.find(item => item.id === parent)?.components.collider;
            this.hits.push({ id: owner ? parent : id, hit });
        }
        this.pivot = null;
        if (this.selected && poses.has(this.selected)) {
            const origin = poses.get(this.selected).origin;
            const [x,y] = this.pivot = project(origin);
            for (const [axis, color, label] of [[unit[0], '#ff8e7d', 'X'], [unit[1], '#bcf9a0', 'Y']]) {
                const [u,v] = project(add(origin, mul(axis, 45 / scale)));
                line([x,y],[u,v],color,2.4);
                ctx.fillStyle = color;
                ctx.font = 'bold 12px monospace';
                ctx.fillText(label, u+3, v-2);
            }
            ctx.fillStyle = '#c3fa9c';
            ctx.fillRect(x-6, y-6, 12, 12);
            ctx.strokeStyle = '#0c251a';
            ctx.lineWidth = 2;
            ctx.strokeRect(x-6, y-6, 12, 12);
            if (this.drag?.id) {
                ctx.fillStyle = '#f6fff9';
                ctx.fillText(this.drag.value.join('  '), x+12, y+21);
            }
        }
        ctx.setTransform(1,0,0,1,0,0);
    }

    start(e) {
        if (!this.enabled || e.button || this.drag) return;
        const x = e.offsetX, y = e.offsetY;
        this.canvas.setPointerCapture(e.pointerId);
        const target = this.entities.find(item => item.id === this.selected);
        if (target && this.pivot && Math.hypot(x - this.pivot[0], y - this.pivot[1]) < 12) {
            const start = target.components.transform.translation;
            this.drag = { id: target.id, parent: this.poses.get(target.parent), x, y, start, value: start };
        } else {
            const picked = this.hits.findLast(({ hit }) => this.ctx.isPointInPath(hit, x, y));
            this.drag = { x, y, angle: this.angle, pitch: this.pitch, picked: picked?.id };
        }
    }

    move(e) {
        const drag = this.drag;
        if (!drag || !this.canvas.hasPointerCapture(e.pointerId)) return;
        const dx = e.offsetX - drag.x, dy = e.offsetY - drag.y;
        if (!drag.moved && Math.hypot(dx, dy) < 3) return;
        drag.moved = true;
        if (drag.id) {
            const c = Math.cos(this.angle), s = Math.sin(this.angle), y = dy / Math.sin(this.pitch);
            const delta = localDelta(drag.parent, mul([c*dx+s*y, s*dx-c*y, 0], 1 / this.scale));
            if (!delta) return;
            drag.value = add(drag.start, delta).map((v, i) =>
                Math.abs(delta[i]) < 1e-9 ? drag.start[i] : e.shiftKey ? Math.round(v*2)/2 : round(v));
        } else {
            this.angle = drag.angle - dx * 0.006;
            this.pitch = Math.max(0.19, Math.min(Math.PI / 2, drag.pitch + dy * 0.006));
        }
        this.draw();
    }

    cancel() {
        this.drag = null;
        this.draw();
    }

    finish(e) {
        const drag = this.drag;
        if (!drag || !this.canvas.hasPointerCapture(e.pointerId)) return;
        this.cancel();
        if (drag.id && drag.value.some((v,i) => v !== drag.start[i])) {
            this.onChange({ entity: drag.id, field: 'translation', value: drag.value });
        } else if (!drag.moved && !drag.id) {
            this.onSelect(drag.picked);
        }
    }
}
