import assert from "node:assert/strict";
import { chromium } from "playwright";
import { pathToFileURL } from "node:url";
const browser = await chromium.launch({
  channel: "chrome",
  args: ["--enable-unsafe-swiftshader"],
});
try {
  const p = await browser.newPage({ viewport: { width: 1000, height: 650 } });
  const errors = [];
  p.on("pageerror", (e) => errors.push(e.message));
  p.on("console", (m) => {
    if (m.type() === "error") errors.push(m.text());
  });
  await p.addInitScript(() => {
    window.requestAnimationFrame = (f) => (window.draw = f);
  });
  await p.goto(pathToFileURL("dist/index.html").href);
  const step = (n = 1, dt = 100) =>
    p.evaluate(
      ([n, dt]) => {
        for (let i = 0; i < n; i++)
          window.draw((window.t = (window.t || performance.now()) + dt));
      },
      [n, dt],
    );

  const start = async () => {
    await p.locator("#start").evaluate((el) => {
      const r = el.getBoundingClientRect();
      window.xy = [r.x + r.width / 2, r.y + r.height / 2];
    });
    await p.mouse.click(...(await p.evaluate(() => window.xy)));
    await step();
  };
  const check = async (pattern) =>
    assert.match(await p.evaluate(() => document.body.innerText), pattern);
  await step();
  await start();
  await step(19);
  await p.evaluate(() => (Math.random = () => 0.5));
  await check(/00:58/);
  await p.mouse.down();
  await p.mouse.up();
  await step(5);
  await check(/지운 수\s*2/);
  await step(45, 245);
  await check(/생존 실패[\s\S]*2마리/);
  await start();
  await check(/♥♥♥[\s\S]*01:00[\s\S]*지운 수\s*0/);
  await p.keyboard.press("Escape");
  await step();
  await check(/일시정지/);
  await start();
  await p.evaluate(() =>
    document.dispatchEvent(new MouseEvent("mousemove", { movementY: -170 })),
  );
  for (let i = 0; i < 44; i++) {
    await p.mouse.down();
    await p.mouse.up();
    await step(2, 200);
    await p.keyboard.down("s");
    await step(5, 202);
    await p.keyboard.up("s");
    if (await p.evaluate(() => !document.querySelector("main").hidden)) break;
  }
  await check(/생존 성공/);
  assert.deepEqual(errors, []);
  console.log("Chrome 게임 흐름 검증 통과");
} finally {
  await browser.close();
}
