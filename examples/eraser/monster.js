import * as T from "three";

const N = 64,
  texel = 2 / N;
const center = (i) => (i + 0.5) * texel - 1;
const index = (x) => Math.floor((x + 1) / texel);
const { sin, cos, hypot } = Math;

function makeDoodle() {
  const vertices = [],
    colors = [],
    ink = [],
    inkColors = [];
  function solid(g, hex) {
    const p = g.getAttribute("position"),
      c = new T.Color(hex);
    for (let i = 0; i < g.index.count; i++) {
      const k = g.index.getX(i);
      vertices.push(p.getX(k), p.getY(k), p.getZ(k));
      colors.push(c.r, c.g, c.b);
    }
    g.dispose();
  }
  function oval(x, y, z, w, h, d, color, angle = 0) {
    solid(
      new T.SphereGeometry(1, 16, 10)
        .scale(w, h, d)
        .rotateZ(angle)
        .translate(x, y, z),
      color,
    );
  }
  const lump = (x, y, z) =>
    1 +
    0.041 * sin(x * 8 + y * 4) * cos(z * 8) +
    0.024 * sin(12 * y + 7 * z - 3 * x);
  const body = new T.SphereGeometry(1, 40, 26);
  const p = body.attributes.position;
  for (let i = 0; i < p.count; i++) {
    const x = p.getX(i),
      y = p.getY(i),
      z = p.getZ(i),
      r = lump(x, y, z);
    p.setXYZ(i, 0.738 * x * r, 0.79 + 0.65 * y * r, 0.623 * z * r);
  }
  solid(body, 0x383841);
  for (const side of [-1, 1]) {
    oval(side * 0.34, 0.129, 0.045, 0.214, 0.138, 0.254, 0x26262e);
    oval(side * 0.236, 0.827, 0.568, 0.18, 0.18, 0.089, 0xfffbe3);
    oval(side * 0.197, 0.807, 0.647, 0.05, 0.09, 0.024, 0x181821);
    oval(side * 0.186, 0.847, 0.67, 0.017, 0.021, 0.009, 0xfffbe3);
    oval(
      side * 0.241,
      0.969,
      0.621,
      0.237,
      0.062,
      0.061,
      0x15151e,
      side * 0.41,
    );
    oval(
      side * 0.093,
      0.548,
      0.592,
      0.105,
      0.029,
      0.022,
      0xfffbe3,
      -side * 0.31,
    );
    oval(side * 0.127, 0.508, 0.59, 0.031, 0.05, 0.019, 0xfffbe3);
  }

  // Each orbit tilts through the volume so the scribbles remain visible from behind.
  for (let l = 0; l < 24; l++) {
    const tilt = l * 2.4,
      pitch = 0.81 * sin(l * 3.5);
    const c = new T.Color([0x22222c, 0x565361, 0x161621][l % 3]);
    let last;
    for (let i = 0; i <= 76; i++) {
      const a = i * 0.087 + l,
        b = sin(a) * sin(pitch);
      const x = cos(a) * cos(tilt) + b * sin(tilt);
      const y = sin(a) * cos(pitch);
      const z = cos(a) * sin(tilt) - b * cos(tilt);
      const r =
        lump(x, y, z) + 0.045 + 0.047 * sin(5 * a + l) + 0.012 * sin(37 * a);
      const point = [0.738 * x * r, 0.79 + 0.65 * y * r, 0.623 * z * r];
      if (last && !(z > 0.59 && y > -0.55 && y < 0.55 && Math.abs(x) < 0.59)) {
        ink.push(...last, ...point);
        inkColors.push(c.r, c.g, c.b, c.r, c.g, c.b);
      }
      last = point;
    }
  }
  function geometry(points, rgb) {
    const g = new T.BufferGeometry();
    g.setAttribute("position", new T.Float32BufferAttribute(points, 3));
    g.setAttribute("color", new T.Float32BufferAttribute(rgb, 3));
    return g;
  }
  const mesh = geometry(vertices, colors);
  mesh.computeVertexNormals();

  // Rasterize the solid footprint once. Decorative loose strokes cannot inflict damage.
  const footprint = new Uint8Array(N * N);
  for (let i = 0; i < vertices.length; i += 9) {
    const [ax, , az, bx, , bz, cx, , cz] = vertices.slice(i, i + 9);
    const det = (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
    if (Math.abs(det) < 1e-9) continue;
    for (
      let j = index(Math.min(az, bz, cz));
      j <= index(Math.max(az, bz, cz));
      j++
    ) {
      for (
        let k = index(Math.min(ax, bx, cx));
        k <= index(Math.max(ax, bx, cx));
        k++
      ) {
        const x = center(k) - ax,
          z = center(j) - az;
        const u = (x * (cz - az) - z * (cx - ax)) / det;
        const v = (z * (bx - ax) - x * (bz - az)) / det;
        if (u >= 0 && v >= 0 && u + v <= 1) footprint[j * N + k] = 1;
      }
    }
  }
  return {
    mesh,
    lines: geometry(ink, inkColors),
    footprint,
    total: footprint.reduce((a, b) => a + b),
  };
}

const shape = makeDoodle();

function maskMaterial(material, mask, graphite = false) {
  material.customProgramCacheKey = () => (graphite ? "pencil" : "cut");
  material.onBeforeCompile = (shader) => {
    shader.uniforms.erased = { value: mask };
    shader.vertexShader =
      "varying vec3 localPoint;\n" +
      shader.vertexShader.replace(
        "#include <begin_vertex>",
        "#include <begin_vertex>\nlocalPoint = position;",
      );
    shader.fragmentShader =
      "varying vec3 localPoint; uniform sampler2D erased;\n" +
      shader.fragmentShader.replace(
        "void main() {",
        `void main() {
        if(texture2D(erased, localPoint.xz*.5+.5).r>.5) discard;`,
      );
    if (graphite)
      shader.fragmentShader = shader.fragmentShader.replace(
        "#include <color_fragment>",
        `#include <color_fragment>
        if(diffuseColor.r < .15){
          vec2 sheet = vec2(localPoint.x+.67*localPoint.z,localPoint.y);
          float grain = fract(sin(dot(floor(sheet*188.),vec2(76.1,18.9)))*43758.53);
          float hatch = sin(116.*(sheet.x-sheet.y)+grain*2.);
          float crossLine = sin(191.*(sheet.x+sheet.y));
          diffuseColor.rgb *= .61 + grain*.68 + .73*smoothstep(.44,.93,hatch) + .32*crossLine;
        }`,
      );
  };
  return material;
}

export function createMonster() {
  const root = new T.Group();
  const pixels = new Uint8Array(N * N);
  const mask = new T.DataTexture(pixels, N, N, T.RedFormat);
  mask.needsUpdate = true;
  const body = new T.Mesh(
    shape.mesh,
    maskMaterial(
      new T.MeshLambertMaterial({
        vertexColors: true,
        side: T.DoubleSide,
      }),
      mask,
      true,
    ),
  );
  body.castShadow = true;
  body.customDepthMaterial = maskMaterial(
    new T.MeshDepthMaterial({
      depthPacking: T.RGBADepthPacking,
      side: T.DoubleSide,
    }),
    mask,
  );
  const lines = new T.LineSegments(
    shape.lines,
    maskMaterial(new T.LineBasicMaterial({ vertexColors: true }), mask),
  );
  root.add(body, lines);
  let count = 0;
  const local = (v) => root.worldToLocal(v.clone());

  return {
    root,
    get fraction() {
      return count / shape.total;
    },
    erase(from, to, halfWidth, halfDepth) {
      const a = local(from),
        b = local(to);
      halfWidth /= root.scale.x;
      halfDepth /= root.scale.x;
      const reach = 1 + halfWidth + halfDepth;
      if (
        Math.min(a.x, b.x) > reach ||
        Math.max(a.x, b.x) < -reach ||
        Math.min(a.z, b.z) > reach ||
        Math.max(a.z, b.z) < -reach
      )
        return 0;
      const length = hypot(b.x - a.x, b.z - a.z);
      const dx = length ? (b.x - a.x) / length : 0,
        dz = length ? (b.z - a.z) / length : 1;
      const before = count;
      let dirty = false;
      for (let j = 0; j < N; j++) {
        const z = center(j) - a.z;
        for (let i = 0; i < N; i++) {
          const k = j * N + i;
          if (pixels[k]) continue;
          const x = center(i) - a.x,
            along = dx * x + dz * z;
          if (
            along < -halfDepth ||
            along > length + halfDepth ||
            Math.abs(dz * x - dx * z) > halfWidth
          )
            continue;
          pixels[k] = 255;
          count += shape.footprint[k];
          dirty = true;
        }
      }
      if (dirty) mask.needsUpdate = true;
      return count - before;
    },
    touches(worldPoint, radius) {
      const { x, z } = local(worldPoint);
      radius /= root.scale.x;
      for (
        let j = Math.max(0, index(z - radius));
        j <= Math.min(N - 1, index(z + radius));
        j++
      ) {
        for (
          let i = Math.max(0, index(x - radius));
          i <= Math.min(N - 1, index(x + radius));
          i++
        ) {
          const k = j * N + i;
          if (!shape.footprint[k] || pixels[k]) continue;
          const u = Math.max(0, Math.abs(center(i) - x) - texel / 2);
          const v = Math.max(0, Math.abs(center(j) - z) - texel / 2);
          if (u * u + v * v <= radius * radius) return true;
        }
      }
      return false;
    },
    animate(time, occluded) {
      const stride = sin(time * 9);
      body.scale.y = lines.scale.y = 1 + 0.046 * stride;
      body.position.y = lines.position.y = 0.062 * Math.abs(stride);
      for (const { material } of [body, lines]) {
        material.opacity = occluded ? 0.22 : 1;
        material.transparent = !!occluded;
        material.depthWrite = !occluded;
      }
    },
    dispose() {
      mask.dispose();
      body.material.dispose();
      body.customDepthMaterial.dispose();
      lines.material.dispose();
    },
  };
}
