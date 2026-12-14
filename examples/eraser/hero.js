import * as T from "three";
import { RoundedBoxGeometry } from "three/addons/geometries/RoundedBoxGeometry.js";

function pencilGrain() {
  const canvas = document.createElement("canvas");
  canvas.width = canvas.height = 512;
  const ctx = canvas.getContext("2d");
  ctx.fillStyle = "#fff";
  ctx.fillRect(0, 0, 512, 512);
  let seed = 31;
  const random = () => (seed = (seed * 16807) % 2147483647) / 2147483647;
  for (let i = 0; i < 12500; i++) {
    const x = random() * 600 - 44,
      y = random() * 600 - 44;
    const length = 2 + random() ** 3 * 36;
    ctx.strokeStyle = `rgba(28,29,61,${random() * 0.42})`;
    ctx.lineWidth = 0.45 + random() * 1.8;
    ctx.beginPath();
    ctx.moveTo(x, y);
    ctx.lineTo(
      x + length,
      y + (i % 5 ? -1 : 1) * length * (0.9 + random() * 0.4),
    );
    ctx.stroke();
  }
  const map = new T.CanvasTexture(canvas);
  map.wrapS = map.wrapT = T.RepeatWrapping;
  return map;
}

function group(parent, x, y, z) {
  const child = new T.Group();
  child.position.set(x, y, z);
  parent.add(child);
  return child;
}

function mesh(parent, geometry, material, x, y, z) {
  const child = new T.Mesh(geometry, material);
  child.position.set(x, y, z);
  child.castShadow = child.receiveShadow = true;
  parent.add(child);
  return child;
}

// 두 가장자리를 함께 움직여 목도리가 뒤집혀도 폭과 줄무늬를 유지한다.
function scarfTail(parent, length, width, slope, phase) {
  const segments = 20;
  const geo = new T.PlaneGeometry(1, 1, 1, segments);
  const canvas = document.createElement("canvas");
  canvas.width = 64;
  canvas.height = 256;
  const ctx = canvas.getContext("2d");
  ctx.fillStyle = "#9e4a1d";
  ctx.fillRect(0, 0, 64, 256);
  ctx.fillStyle = "#ffbb16";
  ctx.fillRect(3, 0, 58, 252);
  ctx.fillStyle = "#fff4c2";
  ctx.fillRect(3, 220, 58, 11);
  ctx.fillRect(3, 237, 58, 4);
  const map = new T.CanvasTexture(canvas);
  map.colorSpace = T.SRGBColorSpace;
  const tail = mesh(
    parent,
    geo,
    new T.MeshLambertMaterial({ map, side: T.DoubleSide }),
    -0.14,
    0.91,
    0.3,
  );
  tail.frustumCulled = false;
  return (t, speed) => {
    const pos = geo.attributes.position;
    for (let i = 0; i <= segments; i++) {
      const u = i / segments,
        d = length * u;
      const wave = Math.sin(7 * u - t * 5 + phase);
      const x = -d * (0.83 - speed * 0.38) + d * 0.08 * Math.sin(t * 3 + phase);
      const y = d * (slope + speed * 0.4) + u * wave * (0.055 + speed * 0.07);
      const z = d * (0.53 + speed * 0.43);
      pos.setXYZ(i * 2, x, y + width / 2, z - wave * 0.034);
      pos.setXYZ(i * 2 + 1, x, y - width / 2, z + wave * 0.034);
    }
    pos.needsUpdate = true;
    geo.computeVertexNormals();
  };
}

export function createHero() {
  const root = new T.Group();
  const body = group(root, 0, 0, 0);
  const hood = group(body, 0, 1.31, -0.04);
  const grain = pencilGrain();
  const pigment = (color) => new T.MeshLambertMaterial({ color, map: grain });
  const blue = pigment(0x2683ff),
    navy = pigment(0x153987),
    sky = pigment(0x71caff);
  const ink = pigment(0x11234f),
    cream = pigment(0xfff6d8),
    gold = pigment(0xffba0b);
  const blush = pigment(0xff9377);
  const edge = new T.MeshBasicMaterial({ color: 0x10295f, side: T.BackSide });
  const sphere = new T.SphereGeometry(1, 28, 20);
  function oval(parent, material, x, y, z, w, h, d, outline = 0) {
    const part = mesh(parent, sphere, material, x, y, z);
    part.scale.set(w, h, d);
    if (outline) {
      const border = mesh(part, sphere, edge, 0, 0, 0);
      border.scale.set(1 + outline / w, 1 + outline / h, 1 + outline / d);
      border.castShadow = border.receiveShadow = false;
    }
    return part;
  }

  oval(body, blue, 0, 0.61, 0, 0.32, 0.38, 0.275, 0.013);
  oval(body, navy, 0, 0.4, 0, 0.305, 0.106, 0.25);
  oval(hood, blue, 0, 0, 0, 0.495, 0.456, 0.462, 0.016);
  oval(hood, navy, 0, -0.045, -0.217, 0.443, 0.364, 0.292);
  oval(hood, cream, 0, -0.05, -0.252, 0.409, 0.332, 0.269);
  oval(hood, ink, 0, -0.135, -0.513, 0.034, 0.022, 0.013);

  const legs = [];
  for (const side of [-1, 1]) {
    oval(
      hood,
      blue,
      side * 0.333,
      0.38,
      0,
      0.135,
      0.151,
      0.106,
      0.012,
    ).rotation.z = -side * 0.45;
    oval(hood, sky, side * 0.344, 0.39, -0.069, 0.085, 0.095, 0.043);
    oval(hood, ink, side * 0.156, -0.042, -0.5, 0.039, 0.071, 0.024);
    oval(hood, cream, side * 0.153, -0.017, -0.522, 0.012, 0.015, 0.006);
    oval(
      hood,
      blush,
      side * 0.235,
      -0.114,
      -0.468,
      0.058,
      0.032,
      0.015,
    ).rotation.y = -side * 0.5;

    const leg = group(root, side * 0.159, 0.393, 0);
    legs.push(leg);
    oval(leg, navy, 0, -0.139, 0, 0.102, 0.186, 0.105, 0.009);
    oval(leg, blue, 0, -0.263, -0.042, 0.131, 0.11, 0.181, 0.01);
    oval(leg, cream, 0, -0.34, -0.043, 0.134, 0.048, 0.184, 0.006);
    oval(leg, gold, 0, -0.239, 0.119, 0.06, 0.034, 0.015);

    const sleeve = oval(
      root,
      blue,
      side * 0.327,
      0.615,
      -0.281,
      0.121,
      0.131,
      0.334,
      0.011,
    );
    sleeve.rotation.set(-0.54, -side * 0.34, 0);
    oval(
      root,
      sky,
      side * 0.41,
      0.484,
      -0.472,
      0.129,
      0.144,
      0.067,
    ).rotation.x = -0.54;
    oval(root, cream, side * 0.435, 0.452, -0.565, 0.121, 0.133, 0.103, 0.009);
    oval(root, cream, side * 0.344, 0.472, -0.573, 0.058, 0.075, 0.065);
  }

  const star = new T.Shape();
  for (let i = 0; i < 10; i++) {
    const a = (i * Math.PI) / 5,
      radius = i % 2 ? 0.072 : 0.14;
    const x = Math.sin(a) * radius,
      y = Math.cos(a) * radius;
    if (i) star.lineTo(x, y);
    else star.moveTo(x, y);
  }
  star.closePath();
  const patch = group(hood, 0.197, 0.071, 0.407);
  patch.rotation.set(-0.155, 0.39, -0.22);
  oval(patch, navy, 0, 0, 0, 0.18, 0.18, 0.036);
  oval(patch, cream, 0, 0, 0.01, 0.161, 0.161, 0.032);
  mesh(patch, new T.ShapeGeometry(star), gold, 0, 0, 0.044);
  const seam = new T.BufferGeometry().setFromPoints(
    Array.from({ length: 61 }, (_, i) => {
      const a = (i * Math.PI) / 60 - 1.29;
      return new T.Vector3(-0.055, 0.458 * Math.sin(a), 0.464 * Math.cos(a));
    }),
  );
  const stitches = new T.Line(
    seam,
    new T.LineDashedMaterial({
      color: 0xbde7ff,
      dashSize: 0.04,
      gapSize: 0.024,
    }),
  );
  stitches.computeLineDistances();
  hood.add(stitches);

  oval(body, gold, 0, 0.93, 0, 0.366, 0.121, 0.36, 0.009).rotation.z = 0.09;
  oval(body, gold, -0.144, 0.92, 0.303, 0.133, 0.115, 0.114, 0.009);
  const tails = [
    scarfTail(body, 0.64, 0.135, -0.58, 1.2),
    scarfTail(body, 0.92, 0.174, -0.16, 0),
  ];

  const rubber = group(root, 0, 0, -1.15);
  const rubberMap = grain.clone();
  rubberMap.repeat.set(3, 2);
  const pink = new T.MeshStandardMaterial({
    color: 0xff709d,
    roughness: 0.96,
    bumpMap: rubberMap,
    bumpScale: 0.018,
  });
  mesh(
    rubber,
    new RoundedBoxGeometry(2.2, 0.61, 1.1, 4, 0.105),
    pink,
    0,
    0.31,
    0,
  );
  const print = pigment(0xe15388);
  const stamp = mesh(
    rubber,
    new T.ShapeGeometry(star),
    print,
    0.766,
    0.616,
    0.214,
  );
  stamp.rotation.set(-Math.PI / 2, 0, -0.28);
  stamp.scale.setScalar(0.78);

  function animate(time, run, attack, hurt) {
    const stride = time * 15;
    const speed = Math.max(run, attack);
    const bob =
      0.013 * Math.sin(time * 3.5) + speed * 0.055 * Math.abs(Math.sin(stride));
    body.position.y = bob - attack * 0.131;
    body.rotation.x = -attack * 0.215 - run * 0.064 + hurt * 0.145;
    hood.rotation.z =
      speed * 0.048 * Math.cos(stride) + hurt * Math.sin(time * 43) * 0.1;
    hood.rotation.y = Math.sin(time * 1.74) * 0.063;
    for (let i = 0; i < 2; i++) {
      legs[i].rotation.x =
        (i ? 1 : -1) * Math.sin(stride) * speed * 0.82 - attack * 0.47;
      legs[i].position.y = 0.393 + Math.max(0, legs[i].rotation.x) * 0.081;
      tails[i](time, speed);
    }
    rubber.scale.set(1 + attack * 0.04, 1 - attack * 0.157, 1 + attack * 0.02);
  }
  animate(0, 0, 0, 0);
  return { root, animate };
}
