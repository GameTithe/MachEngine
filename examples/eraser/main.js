import { sunlight } from "./sunlight.js";
import * as T from "three";
import { createHero } from "./hero.js";
import { buildWorld } from "./world.js";
import { createMonster } from "./monster.js";

const $ = (s) => document.querySelector(s),
  V = T.Vector3,
  clamp = T.MathUtils.clamp;
const renderer = new T.WebGLRenderer({ antialias: true });
const canvas = renderer.domElement;
document.body.append(canvas);
renderer.shadowMap.enabled = true;
renderer.shadowMap.type = T.PCFSoftShadowMap;
const scene = new T.Scene(),
  camera = new T.PerspectiveCamera(57, 1, 0.07, 90);
function resize() {
  camera.aspect = innerWidth / innerHeight;
  camera.updateProjectionMatrix();
  renderer.setPixelRatio(Math.min(devicePixelRatio, 1.6));
  renderer.setSize(innerWidth, innerHeight);
}
resize();
window.addEventListener("resize", resize);
buildWorld(scene);
const sun = new T.DirectionalLight(0xffefd9, 2);
sun.position.set(-7, 12, 5);
sun.castShadow = true;
Object.assign(sun.shadow.camera, {
  left: -16,
  right: 16,
  top: 16,
  bottom: -16,
  near: 0.1,
  far: 40,
});
sun.shadow.mapSize.set(2048, 2048);
sun.shadow.normalBias = 0.025;
sun.shadow.bias = -0.00025;
scene.add(sun, new T.HemisphereLight(0xfffaff, 0xffdec9, 1.68));
const hero = createHero(),
  pos = hero.root.position,
  enemies = new Set(),
  keys = new Set();
scene.add(hero.root);
const lightBreeze = sunlight(scene, sun);
let mode = "title",
  time = 0,
  yaw = 0,
  pitch = 0.36,
  hp = 3,
  total = 0,
  best = 0,
  immune = 0,
  next = 4,
  dash,
  cool = 0,
  shake = 0,
  stop = 0,
  run = 0;
const focus = new V(),
  forward = () => new V(-Math.sin(yaw), 0, -Math.cos(yaw)),
  right = () => new V(Math.cos(yaw), 0, -Math.sin(yaw));
function spawn(x, z, speed = 2) {
  const m = createMonster();
  m.root.position.set(x, 0, z);
  m.root.lookAt(pos);
  m.speed = speed;
  enemies.add(m);
  scene.add(m.root);
}
function remove(m) {
  scene.remove(m.root);
  enemies.delete(m);
  m.dispose();
}
pos.set(1.25, 0, 4);
hero.root.rotation.y = -0.58;
spawn(3.6, 0.35);
spawn(0.9, -1.6);
spawn(6.1, -4.5);
spawn(2.7, -6.8);
camera.position.set(0, 3.45, 8);
camera.rotation.x = -0.39;

let audio,
  buffer,
  muted = false;
$("#sound").onclick = () => {
  muted = !muted;
  $("#waves").setAttribute(
    "d",
    muted ? "M16 9l6 6m0-6-6 6" : "M16 8q4 4 0 8m3-11q7 7 0 14",
  );
};
function sound(freq, length, gain, pan = 0) {
  if (!audio || muted) return;
  const n = audio.createBufferSource(),
    filter = audio.createBiquadFilter(),
    volume = audio.createGain(),
    stereo = audio.createStereoPanner();
  n.buffer = buffer;
  filter.type = "bandpass";
  filter.frequency.value = freq;
  stereo.pan.value = clamp(pan, -1, 1);
  volume.gain.value = gain;
  volume.gain.exponentialRampToValueAtTime(0.001, audio.currentTime + length);
  n.connect(filter).connect(volume).connect(stereo).connect(audio.destination);
  n.start(0, 0, length);
}
const dust = new T.InstancedMesh(
  new T.BoxGeometry(),
  new T.MeshLambertMaterial({ color: 0x625d63 }),
  300,
);
dust.count = 0;
dust.frustumCulled = false;
scene.add(dust);
const bits = [],
  dummy = new T.Object3D();
function burst(p, d, count) {
  for (let i = 0; i < count && bits.length < 300; i++) {
    const r = () => Math.random() - 0.5;
    bits.push({
      p: p.clone().add(new V(r() * 1.4, 0.12, r())),
      v: new V(r() * 7, 1 + Math.random() * 4, r() * 7).addScaledVector(d, 3),
      life: 0.24 + Math.random() * 0.32,
    });
  }
}
function particles(dt) {
  dust.count = 0;
  for (let i = bits.length - 1; i >= 0; i--) {
    const b = bits[i];
    b.v.y -= 13 * dt;
    b.p.addScaledVector(b.v, dt);
    if ((b.life -= dt) <= 0 || b.p.y < 0) {
      bits.splice(i, 1);
      continue;
    }
    dummy.position.copy(b.p);
    dummy.rotation.set(i, b.life * 14, i * 0.7);
    dummy.scale.set(0.24, 0.1, 0.11).multiplyScalar(b.life);
    dummy.updateMatrix();
    dust.setMatrixAt(dust.count++, dummy.matrix);
  }
  dust.instanceMatrix.needsUpdate = true;
}
function hud() {
  $("#hp").textContent = "♥".repeat(hp) + "♡".repeat(3 - hp);
  $("time").textContent =
    time < 1 ? "01:00" : "00:" + String(Math.ceil(60 - time)).padStart(2, "0");
  $("aside span").textContent = total;
}
function menu(state) {
  mode = state;
  keys.clear();
  document.exitPointerLock?.();
  $("main").hidden = false;
  $("aside").hidden = true;
  $("#logo").hidden = true;
  $("h2").textContent =
    state === "pause"
      ? "일시정지"
      : state === "win"
        ? "생존 성공!"
        : "생존 실패";
  $("p").innerHTML =
    state === "pause"
      ? "계속하려면 아래 버튼을 눌러주세요."
      : "지운 몬스터　" +
        total +
        "마리<br>한 번에 가장 많이 지운 수　" +
        best +
        "마리";
  $("#start").textContent = state === "pause" ? "계속하기" : "다시 시작";
}
function reset() {
  for (const m of enemies) remove(m);
  time =
    yaw =
    total =
    best =
    immune =
    cool =
    shake =
    stop =
    run =
    bits.length =
      0;
  pitch = 0.36;
  hp = 3;
  next = 4;
  dash = null;
  pos.set(0, 0, 1);
  focus.copy(pos);
  hero.root.rotation.y = 0;
  spawn(0.55, -9.4, 2.65);
  spawn(1.98, -9.58, 2.65);
  updateCamera(0);
  hud();
}
let locked = false;
$("#start").onclick = () => {
  if (mode !== "pause") reset();
  mode = "play";
  $("main").hidden = true;
  $("aside").hidden = false;
  try {
    canvas.requestPointerLock()?.catch(() => {});
  } catch {}
  if (!audio) {
    audio = new AudioContext();
    buffer = audio.createBuffer(1, audio.sampleRate, audio.sampleRate);
    const data = buffer.getChannelData(0);
    for (let i = 0; i < data.length; i++) data[i] = Math.random() * 2 - 1;
  }
  audio.resume();
};
document.onpointerlockchange = () => {
  if (locked && !document.pointerLockElement && mode === "play") menu("pause");
  locked = !!document.pointerLockElement;
};
window.onblur = () => {
  if (mode === "play") menu("pause");
};
window.onkeydown = (e) => {
  if (mode !== "play") return;
  if (e.code === "Escape") menu("pause");
  else keys.add(e.code);
};
window.onkeyup = (e) => keys.delete(e.code);
document.onmousemove = (e) => {
  if (mode !== "play") return;
  yaw -= e.movementX * 0.0027;
  pitch = clamp(pitch + e.movementY * 0.002, 0.035, 0.84);
};
const ray = new T.Raycaster(),
  page = new T.Plane(new V(0, 1, 0), 0);
canvas.onmousedown = (e) => {
  if (e.button || mode !== "play" || cool > 0) return;
  camera.updateMatrixWorld();
  ray.setFromCamera(new T.Vector2(), camera);
  const point = ray.ray.intersectPlane(page, new V());
  const d =
    point &&
    Math.abs(point.x) <= 12 &&
    Math.abs(point.z) <= 10 &&
    point.clone().sub(pos).dot(forward()) > 0.1
      ? point.sub(pos).normalize()
      : forward();
  hero.root.rotation.y = Math.atan2(-d.x, -d.z);
  dash = { d, t: 0, kills: 0, hits: new Set() };
  cool = 0.51;
  sound(1450, 0.4, 0.45);
};
function bound() {
  pos.x = clamp(pos.x, -11.45, 11.45);
  pos.z = clamp(pos.z, -9.45, 9.45);
}
function push(dt) {
  const a = dash,
    { d } = a;
  const from = pos.clone().addScaledVector(d, 1.15);
  const step = Math.min(dt, 0.29 - a.t);
  pos.addScaledVector(d, step * 15);
  bound();
  const to = pos.clone().addScaledVector(d, 1.15);
  if (from.equals(to)) to.addScaledVector(d, 0.00001);
  if (Math.random() < dt * 60) burst(to, d, 3);
  for (const m of enemies) {
    if (
      m.root.position.distanceToSquared(to) > 10 ||
      !m.erase(from, to, 1.1, 0.55)
    )
      continue;
    if (!a.hits.has(m)) {
      a.hits.add(m);
      shake = 0.075;
      stop = 0.025;
      sound(2400, 0.22, 0.45);
      burst(m.root.position, d, 16);
    }
    if (m.fraction >= 0.62) {
      total++;
      best = Math.max(best, ++a.kills);
      burst(m.root.position, d, a.kills > 1 ? 64 : 32);
      if (a.kills > 1) {
        sound(900, 0.4, 0.95);
        shake = 0.12;
      }
      remove(m);
    }
  }
  a.t += step;
  if (a.t >= 0.29) dash = null;
}
function wave() {
  const angle = yaw + (Math.random() - 0.5) * (time < 19 ? 2.5 : Math.PI * 2);
  const d = new V(-Math.sin(angle), 0, -Math.cos(angle));
  const distance = Math.min(12 / Math.abs(d.x), 10 / Math.abs(d.z));
  const p = d.multiplyScalar(distance);
  if (p.distanceTo(pos) < 5) p.negate();
  spawn(p.x, p.z, 2 + time * 0.027 + Math.random() * 0.55);
  next = time + 2.25 - time * 0.029;
}
function tick(dt) {
  time = Math.min(60, time + dt);
  immune -= dt;
  cool -= dt;
  if (time >= next) wave();
  if (dash) push(dt);
  else {
    const axis = (a, b) =>
      Number(keys.has("Key" + a)) - Number(keys.has("Key" + b));
    const move = forward()
      .multiplyScalar(axis("W", "S"))
      .addScaledVector(right(), axis("D", "A"))
      .normalize();
    run = T.MathUtils.damp(run, move.length(), 15, dt);
    pos.addScaledVector(move, dt * 4.3);
    bound();
    if (move.lengthSq()) {
      const diff = Math.atan2(-move.x, -move.z) - hero.root.rotation.y;
      hero.root.rotation.y +=
        Math.atan2(Math.sin(diff), Math.cos(diff)) * (1 - Math.exp(-18 * dt));
    }
  }
  for (const m of enemies) {
    const p = m.root.position,
      d = pos.clone().sub(p),
      dist = d.length();
    if (dist > 0.08) {
      if (!dash?.hits.has(m)) m.root.lookAt(pos);
      p.addScaledVector(d, Math.min(1, (m.speed * dt) / dist));
    }
    if (dist < 5 && d.dot(forward()) > 0 && (!m.warn || time > m.warn)) {
      m.warn = time + 1.2;
      sound(500, 0.38, 0.32, -d.dot(right()) / dist || 0);
    }
    if (immune <= 0 && m.touches(pos, 0.32)) {
      hp--;
      immune = 1.7;
      shake = 0.15;
      sound(250, 0.48, 1);
      if (!hp) break;
    }
  }
  if (!hp || time >= 60) menu(hp ? "win" : "loss");
}
function updateCamera(dt) {
  focus.lerp(pos, 1 - Math.exp(-16 * dt));
  const boost = Math.max(0, 1 - Math.abs(cool - 0.29) / 0.23);
  camera.position
    .copy(focus)
    .addScaledVector(forward(), -5.4 * Math.cos(pitch) - boost * 0.25)
    .addScaledVector(right(), 0.69);
  camera.position.y = 1.24 + 5.4 * Math.sin(pitch);
  camera.rotation.set(-pitch, yaw, 0, "YXZ");
  camera.position.y += shake * (Math.random() - 0.5);
  shake *= Math.exp(-16 * dt);
  camera.fov = 57 + boost * 4;
  camera.updateProjectionMatrix();
}
let last = performance.now();
function frame(now) {
  let dt = Math.min(0.25, (now - last) / 1000);
  last = now;
  if (mode === "play") {
    const elapsed = dt;
    while (dt > 0 && mode === "play") {
      const step = Math.min(dt, 1 / 100);
      if (stop > 0) stop -= step;
      else tick(step);
      dt -= step;
    }
    updateCamera(elapsed);
    particles(elapsed);
    hud();
  }
  if (mode === "title") {
    camera.position.x = 1.25 - camera.aspect * 0.82;
  }
  if (mode === "play" || mode === "title") {
    const t = mode === "title" ? now * 0.001 : time;
    hero.animate(
      t,
      run,
      dash ? Math.sin((Math.PI * dash.t) / 0.29) : 0,
      Math.max(0, (immune - 1.25) / 0.45),
    );
    const line = new T.Line3(camera.position, pos.clone().setY(0.9));
    for (const m of enemies) {
      const center = m.root.position.clone().setY(0.8);
      m.animate(
        t + m.speed,
        line.closestPointToPoint(center, true, new V()).distanceTo(center) <
          0.85 &&
          center.distanceTo(camera.position) <
            pos.distanceTo(camera.position) - 0.45,
      );
    }
  }
  lightBreeze(now * 0.001);
  renderer.render(scene, camera);
}
renderer.setAnimationLoop(frame);
