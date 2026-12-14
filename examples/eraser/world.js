import * as THREE from "three";
import { mergeGeometries } from "three/addons/utils/BufferGeometryUtils.js";

function canvasMap(width, height, paint) {
  const canvas = document.createElement("canvas");
  canvas.width = width;
  canvas.height = height;
  const context = canvas.getContext("2d");
  paint(context);
  const data = context.getImageData(0, 0, width, height);
  for (let i = 0; i < data.data.length; i += 4) {
    const grain = 19 * (Math.random() - 0.5);
    for (let lane = 0; lane < 3; lane++) data.data[i + lane] += grain;
  }
  context.putImageData(data, 0, 0);
  const map = new THREE.CanvasTexture(canvas);
  map.colorSpace = THREE.SRGBColorSpace;
  map.anisotropy = 8;
  return map;
}

function paper(c) {
  c.fillStyle = "#fff9e8";
  c.fillRect(0, 0, 2304, 1920);
  c.lineJoin = c.lineCap = "round";
  function line(color, width, points) {
    c.strokeStyle = color;
    c.lineWidth = width;
    c.beginPath();
    for (const [x, y] of points) c.lineTo(x, y);
    c.stroke();
  }
  for (let y = 144; y < 1920; y += 96)
    line("#a5c9de", 2.5, [
      [0, y],
      [2304, y],
    ]);
  for (const x of [167, 176])
    line("#ed9a94", 2, [
      [x, 0],
      [x, 1920],
    ]);
  for (let i = 0; i < 24000; i++) {
    const x = Math.random() * 2304,
      y = Math.random() * 1920;
    line("#88532316", 1, [
      [x, y],
      [x + Math.random() * 10, y + Math.random() * 4 - 2],
    ]);
  }

  function sketch(x, y, scale, color, path) {
    for (let i = 0; i < 3; i++) {
      const jitter = () => (Math.random() - 0.5) * 4;
      line(
        color,
        2.6,
        path.map(([u, v]) => [
          x + scale * u + jitter(),
          y + scale * v + jitter(),
        ]),
      );
    }
  }
  const blue = "#4874aa91",
    red = "#ed746a99",
    gold = "#efaa20bb";
  const star = Array.from({ length: 11 }, (_, i) => {
    const a = (i * Math.PI) / 5 - 1.3,
      r = i % 2 ? 0.44 : 1;
    return [Math.cos(a) * r, Math.sin(a) * r];
  });
  const flash = [
    [0, -1],
    [-0.6, 0.1],
    [-0.1, 0],
    [-0.4, 1],
    [0.6, -0.3],
    [0.1, -0.2],
    [0.6, -1],
    [0, -1],
  ];
  sketch(219, 100, 53, gold, star);
  sketch(322, 76, 24, red, star);
  sketch(107, 822, 45, blue, flash);
  sketch(107, 1496, 37, gold, star);
  sketch(2175, 556, 72, gold, flash);
  sketch(2249, 469, 24, blue, star);
  sketch(2204, 1250, 59, red, star);
  sketch(2108, 1322, 29, gold, star);
  sketch(1830, 1849, 43, blue, star);
  sketch(2014, 57, 1, blue, [
    [0, 0],
    [174, -23],
    [85, 82],
    [69, 35],
    [174, -23],
    [90, 24],
    [36, 59],
    [44, 24],
    [0, 0],
  ]);
  for (let i = 0; i < 9; i++) {
    const x = 1720 + i * 31,
      y = 75 + Math.sin(i * 0.78) * 18;
    sketch(x, y, 1, blue, [
      [0, 0],
      [14, Math.cos(i * 0.78) * 7],
    ]);
  }

  const shade = c.createLinearGradient(0, 0, 136, 0);
  shade.addColorStop(0, "#8f674345");
  shade.addColorStop(1, "#8f674300");
  c.fillStyle = shade;
  c.fillRect(0, 0, 136, 1920);
  c.fillStyle = "#5f504a";
  for (let y = 60; y < 1920; y += 120) {
    c.beginPath();
    c.ellipse(42, y, 13, 11, 0, 0, Math.PI * 2);
    c.fill();
  }
}

function wood(c) {
  c.fillStyle = "#e5ad72";
  c.fillRect(0, 0, 2048, 2048);
  for (let y = 0; y < 2048; y += 256) {
    c.fillStyle = "#93593063";
    c.fillRect(0, y, 2048, 2);
    c.fillStyle = "#ffdfa98c";
    c.fillRect(0, y + 2, 2048, 3);
    for (let i = 0; i < 400; i++) {
      const x = Math.random() * 2500 - 450,
        v = y + Math.random() * 256;
      c.strokeStyle = i % 2 ? "#83432014" : "#ffeec532";
      c.lineWidth = Math.random() * 4;
      c.beginPath();
      c.moveTo(x, v);
      c.quadraticCurveTo(x + 180, v + Math.sin(v / 70) * 18, x + 600, v);
      c.stroke();
    }
  }
}

export function buildWorld(scene) {
  scene.background = new THREE.Color("#ffe7c8");
  scene.fog = new THREE.Fog(scene.background, 13, 40);
  function plane(w, h, y, map) {
    const mesh = new THREE.Mesh(
      new THREE.PlaneGeometry(w, h),
      new THREE.MeshStandardMaterial({ map, roughness: 1 }),
    );
    mesh.rotation.x = -Math.PI / 2;
    mesh.position.y = y;
    mesh.receiveShadow = true;
    scene.add(mesh);
  }
  plane(24, 20, 0, canvasMap(2304, 1920, paper));
  const desktop = canvasMap(2048, 2048, wood);
  desktop.wrapS = desktop.wrapT = THREE.RepeatWrapping;
  desktop.repeat.set(3, 3);
  plane(90, 90, -0.51, desktop);

  // The stationery never moves. Bake transforms and colors once to share one draw call.
  const pieces = [];
  function add(shape, color, x, y, z, yaw = 0, roll = 0) {
    const g = shape.index ? shape.toNonIndexed() : shape;
    g.deleteAttribute("uv");
    g.rotateZ(roll).rotateY(yaw).translate(x, y, z);
    const rgb = new Float32Array(g.attributes.position.count * 3);
    const tint = new THREE.Color(color);
    for (let i = 0; i < rgb.length; i += 3) tint.toArray(rgb, i);
    g.setAttribute("color", new THREE.BufferAttribute(rgb, 3));
    pieces.push(g);
  }
  function box(w, h, d, ...args) {
    add(new THREE.BoxGeometry(w, h, d), ...args);
  }
  box(24.25, 0.1, 20.28, "#427793", 0, -0.455, 0);
  for (let i = 0; i < 8; i++) {
    box(
      24,
      0.051,
      20,
      i % 2 ? "#ead9ba" : "#fff7df",
      0.018 * Math.sin(i),
      -0.026 - 0.05 * i,
      0,
    );
  }
  for (let i = 0; i < 16; i++) {
    const z = (i - 7.5) * 1.25;
    add(
      new THREE.TorusGeometry(0.47, 0.049, 8, 32),
      "#646675",
      -12.03,
      -0.017,
      z,
    );
  }
  ["#ee8076", "#ffcc42", "#53c5bc"].forEach((color, i) =>
    box(1.24, 0.028, 1.29, color, 12.15, -0.08 - 0.05 * i, -7.7 + 1.5 * i),
  );

  function pencil(x, z, yaw, color, length, r) {
    function section(start, end, r1, r2, tint, sides = 6) {
      const mid = (start + end) / 2;
      add(
        new THREE.CylinderGeometry(r2, r1, end - start, sides),
        tint,
        x + mid * Math.cos(yaw),
        r - 0.51,
        z - mid * Math.sin(yaw),
        yaw,
        -Math.PI / 2,
      );
    }
    section(-length, 0, r, r, color);
    section(0, r * 3.1, r, r * 0.28, "#f6d594");
    section(r * 3.1, r * 4, r * 0.28, 0.018, color);
    section(-length, -length + 0.33, r * 1.01, r * 1.01, "#fff2cd");
    section(-length - 0.5, -length, r, r, color);
    for (const offset of [0.45, 0.57, 1.89]) {
      section(
        offset - length,
        offset - length + 0.045,
        r * 1.02,
        r * 1.02,
        "#ffd266",
      );
    }
  }
  pencil(-3.8, -11.3, -0.29, "#fdb724", 9.6, 0.49);
  pencil(-5.6, -13.35, -0.42, "#f55450", 8, 0.47);
  pencil(3.9, -11.28, 3.42, "#288ed1", 10.2, 0.49);
  pencil(2, -13.2, 3.47, "#57ba99", 11, 0.47);
  pencil(13.85, 5, -1.76, "#fa7a57", 10, 0.41);
  pencil(-14, -1, 1.78, "#3badd3", 9, 0.42);
  pencil(-1, 12.3, 0.19, "#fdb724", 8, 0.48);
  function clip(x, z, yaw, color) {
    const points = [
      [-0.24, 0.48],
      [-0.24, -0.64],
      [0, -0.9],
      [0.25, -0.64],
      [0.25, 0.64],
      [0, 0.97],
      [-0.36, 0.64],
      [-0.36, -0.67],
      [0, -1.05],
      [0.38, -0.67],
      [0.38, 0.44],
    ].map(([u, v]) => new THREE.Vector3(u, 0, v));
    add(
      new THREE.TubeGeometry(new THREE.CatmullRomCurve3(points), 64, 0.052, 7),
      color,
      x,
      -0.45,
      z,
      yaw,
    );
  }
  clip(14.2, 8.2, -0.65, "#e35057");
  clip(-1.1, -12, 1.1, "#ea6860");
  clip(-15, -6.5, 0.45, "#4581cc");
  const props = new THREE.Mesh(
    mergeGeometries(pieces),
    new THREE.MeshStandardMaterial({ vertexColors: true, roughness: 0.65 }),
  );
  props.castShadow = props.receiveShadow = true;
  scene.add(props);
}
