import * as T from "three";

// A camera-centered panorama keeps the distant peaks still while the desk moves.
export function horizon(scene) {
  const canvas = document.createElement("canvas");
  const w = (canvas.width = 4096),
    h = (canvas.height = w / 2);
  const c = canvas.getContext("2d");
  c.translate(w / 2, h / 2);
  let seed = 322;
  const random = () =>
    (seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 4294967296;
  function wash(top, bottom, colors) {
    const g = c.createLinearGradient(0, top, 0, bottom);
    colors.forEach((color, i) =>
      g.addColorStop(i / (colors.length - 1), color),
    );
    return g;
  }
  function oval(x, y, a, b, color) {
    c.fillStyle = color;
    c.beginPath();
    c.ellipse(x, y, a, b, 0, 0, Math.PI * 2);
    c.fill();
  }
  function fill(points, color) {
    c.fillStyle = color;
    c.beginPath();
    for (const [x, y] of points) c.lineTo(x, y);
    c.closePath();
    c.fill();
  }
  c.fillStyle = wash(-290, 85, [
    "#268cd6",
    "#3db6e2",
    "#8de1ed",
    "#fffae1",
    "#baf2e3",
  ]);
  c.fillRect(-w / 2, -h / 2, w, h);
  const glow = c.createRadialGradient(-95, -28, 6, -95, -28, 240);
  glow.addColorStop(0, "#fffde1");
  glow.addColorStop(0.38, "#fff7bc82");
  glow.addColorStop(1, "#fffdd300");
  oval(-95, -28, 240, 240, glow);
  oval(-95, -28, 16, 16, "#fffef5");
  // Draw over both ends so the sky wraps when the camera crosses north.
  function repeat(fn) {
    const s = seed;
    for (const x of [-w, 0, w]) {
      seed = s;
      c.save();
      c.translate(x, 0);
      fn();
      c.restore();
    }
  }
  repeat(() => {
    for (let i = 0; i < 55; i++) {
      const x = random() * w - w / 2,
        y = random() * 248 - 220;
      const size = 8 + random() * 45;
      const base = wash(y - size, y + 4, ["#fffef1", "#fffbe4", "#d2eef1"]);
      for (let j = -4; j <= 4; j++) {
        const r = size * (1 - 0.18 * Math.abs(j)) * (0.56 + 0.55 * random());
        oval(x + j * size * 0.44, y - r * 0.32, r * 0.85, r * 0.66, base);
      }
      oval(x, y, size * 2.3, size * 0.13, base);
      oval(x + size * 1.3, y + size * 0.19, size * 1.5, 1, "#ffffeede");
    }
    for (let i = 0; i < 75; i++) {
      oval(
        random() * w - w / 2,
        random() * 180 - 144,
        12 + random() * 44,
        0.3 + random() * 1.2,
        "#ffffedbe",
      );
    }
  });
  const layers = [
    ["#84c3db", "#c6e5ed", "#d4f2ee"],
    ["#549cb9", "#a8dede", "#96d7c8"],
    ["#327f94", "#83ccc1", "#77bfa0"],
    ["#226b7c", "#69b6af", "#67b992"],
  ];
  layers.forEach(([dark, mist, light], layer) => {
    const base = 41 + layer * 26;
    const paint = wash(base - 48, base + 27, [dark, mist]);
    const width = 128;
    repeat(() => {
      for (let i = -16; i < 16; i++) {
        const x = i * width + random() * 80 - 40;
        const y = base - 24 - random() * 37;
        const points = [
          [x - 125, base + 25],
          [x - 47, y + 23],
          [x - 31, y + 19],
          [x - 12, y + 3],
          [x, y],
          [x + 14, y + 7],
          [x + 20, y + 18],
          [x + 42, y + 25],
          [x + 120, base + 22],
        ];
        const ridge = [];
        for (let j = 1; j < points.length; j++) {
          const [a, b] = points[j - 1],
            [u, v] = points[j];
          for (let k = 0; k < 8; k++) {
            ridge.push([
              a + ((u - a) * k) / 8,
              b + ((v - b) * k) / 8 - random() * 3,
            ]);
          }
        }
        fill([...ridge, [x + 120, h / 2], [x - 125, h / 2]], paint);
        fill(
          [
            ...ridge.slice(8, 32),
            [x, y],
            [x - 8, y + 13],
            [x - 22, y + 16],
            [x - 19, y + 18],
            [x - 43, y + 30],
            [x - 32, y + 22],
          ],
          light,
        );
        if (!layer)
          fill(
            [
              ...ridge.slice(22, 41),
              [x + 7, y + 8],
              [x + 5, y + 5],
              [x - 13, y + 10],
              [x - 12, y + 6],
            ],
            "#fffeef",
          );
        if (layer >= 2)
          for (let j = 0; j < 24; j++) {
            const [a, b] = ridge[12 + Math.floor(random() * 32)];
            fill(
              [
                [a - 2, b + 2],
                [a, b - 1 - random() * 6],
                [a + 2, b + 2],
              ],
              dark,
            );
          }
      }
    });
  });
  c.fillStyle = wash(126, 315, ["#b8eff000", "#b8eff0"]);
  c.fillRect(-w / 2, 126, w, h / 2);
  function island(x, y, s) {
    c.save();
    c.translate(x, y);
    c.scale(s, s);
    fill(
      [
        [-39, 0],
        [36, 0],
        [23, 11],
        [20, 21],
        [10, 18],
        [4, 34],
        [-1, 27],
        [-9, 30],
        [-14, 15],
        [-26, 11],
      ],
      "#51879b",
    );
    fill(
      [
        [-36, 0],
        [5, 0],
        [-7, 13],
        [-9, 24],
        [-16, 11],
        [-28, 10],
      ],
      "#83b1a5",
    );
    oval(0, 0, 39, 5, "#75b677");
    oval(-3, -2, 34, 4, "#cae476");
    for (const [tx, r] of [
      [-21, 6],
      [14, 9],
      [2, 15],
    ]) {
      fill(
        [
          [tx - 2, 0],
          [tx, -r * 1.6],
          [tx + 2, 0],
        ],
        "#51777b",
      );
      oval(tx, -r * 1.6, r, r * 0.83, "#348f86");
      oval(tx - r * 0.38, -r * 1.94, r * 0.8, r * 0.56, "#83c968");
      oval(tx - r * 0.54, -r * 2.14, r * 0.52, r * 0.35, "#d5ed80");
    }
    c.restore();
  }
  island(200, -28, 0.94);
  island(296, -45, 0.4);
  island(-370, -36, 0.6);
  island(1350, -22, 1);
  island(-1260, -19, 0.7);
  const map = new T.CanvasTexture(canvas);
  map.colorSpace = T.SRGBColorSpace;
  map.wrapS = T.RepeatWrapping;
  const sky = new T.Mesh(
    new T.SphereGeometry(53, 96, 48),
    new T.MeshBasicMaterial({
      map,
      fog: false,
      side: T.BackSide,
      depthWrite: false,
    }),
  );
  sky.scale.z = -1;
  sky.rotation.y = Math.PI / 2;
  sky.frustumCulled = false;
  sky.renderOrder = -100;
  sky.onBeforeRender = (_renderer, _scene, camera) => {
    sky.position.setFromMatrixPosition(camera.matrixWorld);
    sky.updateMatrixWorld();
  };
  scene.add(sky);
}
