import * as T from "three";
import { horizon } from "./horizon.js";

// 기본 조명 계산 뒤, 피격·마모 색상을 덧칠하기 전에 명암을 나눈다.
const cel = `
  vec3 lightDir = directionalLights[0].direction;
  float facing = dot(normal, lightDir);
  float edgeWidth = clamp(fwidth(facing), .009, .055);
  float lit = smoothstep(.09-edgeWidth,.09+edgeWidth, facing);
  float gleam = smoothstep(.75-edgeWidth,.75+edgeWidth, facing);
  vec3 shade = mix(vec3(.46,.55,.76), vec3(.95,.94,.90), lit);
  shade += vec3(.27,.17,.08)*gleam;
  vec3 viewDir = normalize(vViewPosition);
  float rim = smoothstep(.62,.79,1.-max(dot(normal,viewDir),0.));
  float glow = rim*smoothstep(-.1,.38,facing);
  vec3 paint = diffuseColor.rgb*shade + vec3(.005,.012,.039)*(1.-lit);
  paint += max(diffuseColor.rgb-.68,vec3(0.))*.28;
  paint += vec3(1.,.78,.38)*(glow*.48+gleam*.047);
  outgoingLight = mix(outgoingLight,paint,.86);
`;

const clouds = `
  vec2 uvWind = groundXZ*.44 + vec2(wind*.071,wind*.028);
  float roll = sin(uvWind.x + .71*sin(uvWind.y*1.7))
             + .64*cos(uvWind.y + uvWind.x*.8)
             + .21*sin(uvWind.x*3.2+uvWind.y*2.6);
  float shade = smoothstep(.55,1.04,roll);
  outgoingLight *= mix(vec3(1.04,1.,.94),vec3(.68,.83,1.05),shade);
`;

function paintMaterial(material, ground, wind) {
  const original = material.onBeforeCompile;
  const key = material.customProgramCacheKey();
  material.customProgramCacheKey = () => key + (ground ? "-clouds" : "-cel");
  material.onBeforeCompile = function (shader, renderer) {
    if (ground) {
      shader.uniforms.wind = wind;
      shader.vertexShader =
        "varying vec2 groundXZ;\n" +
        shader.vertexShader.replace(
          "#include <project_vertex>",
          "groundXZ = (modelMatrix * vec4(transformed,1.)).xz;\n#include <project_vertex>",
        );
      shader.fragmentShader =
        "varying vec2 groundXZ; uniform float wind;\n" + shader.fragmentShader;
    }
    shader.fragmentShader = shader.fragmentShader.replace(
      "#include <opaque_fragment>",
      (ground ? clouds : cel) + "\n#include <opaque_fragment>",
    );
    original.call(this, shader, renderer);
  };
}

function fireflies(scene) {
  const geometry = new T.BufferGeometry();
  const seeds = new Float32Array(3 * 150);
  for (let i = 0; i < seeds.length; i += 3) {
    seeds[i] = Math.random() * 30 - 15;
    seeds[i + 1] = Math.random() * 5 + 0.2;
    seeds[i + 2] = Math.random() * 26 - 13;
  }
  geometry.setAttribute("position", new T.BufferAttribute(seeds, 3));
  const material = new T.ShaderMaterial({
    transparent: true,
    depthWrite: false,
    blending: T.AdditiveBlending,
    uniforms: { wind: { value: 0 } },
    vertexShader: `
      uniform float wind;
      varying float pulse;
      void main(){
        vec3 p=position;
        p.x += sin(wind*.46+p.z)*1.6;
        p.y += .26*sin(wind+p.x);
        vec4 eye = modelViewMatrix*vec4(p,1.);
        gl_Position = projectionMatrix*eye;
        pulse = smoothstep(.6,1.,sin(wind*1.8+p.z*4.))*smoothstep(2.,5.,-eye.z);
        gl_PointSize = clamp(86./max(1.,-eye.z),2.,18.);
      }`,
    fragmentShader: `
      varying float pulse;
      void main(){
        vec2 q=abs(gl_PointCoord*2.-1.);
        float shine=max(0.,1.-sqrt(q.x)-sqrt(q.y)*.8);
        gl_FragColor=vec4(1.,.87,.48,pulse*(shine*2.+.3*max(0.,1.-length(q))));
      }`,
  });
  scene.add(new T.Points(geometry, material));
  return material.uniforms.wind;
}

export function sunlight(scene, sun) {
  scene.fog = new T.Fog(0xb8e9ec, 11, 32);
  sun.position.set(-9, 11, -6);
  sun.color.set(0xffebc5);
  sun.intensity = 2.47;
  const sky = scene.children.find((o) => o.isHemisphereLight);
  sky.color.set(0xafd7ff);
  sky.groundColor.set(0xffddb8);
  sky.intensity = 1.86;
  const wind = fireflies(scene);
  horizon(scene);
  const seen = new WeakSet();
  function style(root) {
    root.traverse((o) => {
      const mat = o.material;
      if (
        !o.isMesh ||
        !mat ||
        !(mat.isMeshStandardMaterial || mat.isMeshLambertMaterial) ||
        seen.has(mat)
      )
        return;
      seen.add(mat);
      const ground =
        o.geometry.type === "PlaneGeometry" &&
        o.geometry.parameters.width >= 20;
      if (ground && o.position.y < 0) {
        o.scale.set(
          36 / o.geometry.parameters.width,
          32 / o.geometry.parameters.height,
          1,
        );
        mat.map.repeat.set(1.2, 1.07);
      }
      paintMaterial(mat, ground, wind);
    });
  }
  style(scene);
  scene.addEventListener("childadded", ({ child }) => style(child));
  return (time) => {
    wind.value = time;
  };
}
