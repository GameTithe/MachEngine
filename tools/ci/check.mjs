import { spawnSync } from "node:child_process";
import { appendFileSync, existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join, resolve } from "node:path";
import { parseArgs } from "node:util";
import { checkInventory, inventory, nightly, select } from "./plan.mjs";

process.chdir(resolve(import.meta.dirname, "../.."));
const { values: options } = parseArgs({ options: {
  lane: { type: "string", default: "local" }, base: { type: "string", default: "origin/main" },
  list: { type: "boolean" }, file: { type: "string", multiple: true },
} });
const lane = options.lane;
const local = lane === "local";
const hosted = process.env.GITHUB_ACTIONS === "true";
const build = "out/build/windows-build-test";
const evidence = resolve("out/ci", lane.match(/^[a-z]+$/)?.[0] ?? "invalid");
const env = { ...process.env, MSBUILDDISABLENODEREUSE: "1", PYTHONDONTWRITEBYTECODE: "1",
  CMAKE_BUILD_PARALLEL_LEVEL: process.env.CMAKE_BUILD_PARALLEL_LEVEL || "3",
  MAHA_WIKI_HOME: join(evidence, "wiki"), MAHA_CLI: resolve(build, "Release/maha.exe") };
if (lane === "gpu") {
  delete env.MAHA_TEST_WARP;
  env.MAHA_TEST_HARDWARE = "1";
} else if (hosted) {
  env.MAHA_TEST_WARP = "1";
  delete env.MAHA_TEST_HARDWARE;
}
function run(command, args, capture = false) {
  const result = spawnSync(command, args, { env, windowsHide: true, encoding: "utf8",
    stdio: capture ? ["ignore", "pipe", "inherit"] : "inherit", maxBuffer: 20 * 1024 * 1024 });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(command + " exited " + (result.signal || result.status));
  return result.stdout;
}
function changes() {
  if (nightly.includes(lane)) return [];
  if (options.file && local) return options.file.map(name => name.replaceAll("\\", "/"));
  if (!/^[a-zA-Z0-9][\w./-]*$/.test(options.base)) throw new Error("Invalid base revision");
  // A PR checks the synthetic merge commit, so compare its tree directly to the event's base.
  const diff = (...args) => run("git", ["diff", "--name-only", "--no-renames", "-z", ...args, "--"], true);
  const files = local ? diff(options.base+"...HEAD") + diff("HEAD") +
    run("git", ["ls-files", "--others", "--exclude-standard", "-z"], true) : diff(options.base, "HEAD");
  return files.split("\0").filter(Boolean);
}
function npm(directory, ...args) {
  // Only fixed scripts and paths are accepted here. Never interpolate filenames in a shell.
  if (process.platform === "win32") run("cmd.exe", ["/d", "/c", "npm.cmd", "--prefix", directory, ...args]);
  else run("npm", ["--prefix", directory, ...args]);
}
function summary(line) {
  console.log(line);
  if (hosted && env.GITHUB_STEP_SUMMARY) appendFileSync(env.GITHUB_STEP_SUMMARY, line+"\n");
}

const plan = select(lane, changes());
summary("### " + lane + " · " + plan.tests.length + " CTest · " +
  (env.MAHA_TEST_WARP === "1" ? "WARP" : "hardware when rendering"));
summary(plan.tests.join(", ") || "No native tests selected");
if (plan.agents) summary("AgentHost + Studio Agent · type checks and offline tests");
if (plan.checks) summary("CI policy tests");
if (options.list) process.exit(0);

mkdirSync(evidence, { recursive: true });
const failures = [];
function step(name, action) {
  try { action(); }
  catch (error) {
    console.error(name, error.message);
    failures.push(name);
  }
}
if (plan.checks) step("ci_policy", () => run(process.execPath, ["--test", "tools/ci/*.test.mjs"]));
if (plan.agents) {
  if (hosted || !existsSync("tools/agent/node_modules/typescript/bin/tsc"))
    step("agent_install", () => npm("tools/agent", "ci", "--ignore-scripts", "--no-audit", "--no-fund"));
  for (const dir of ["agent", "studio-agent"]) {
    step(dir+"_check", () => npm("tools/"+dir, "run", "check"));
    step(dir+"_test", () => npm("tools/"+dir, "test"));
  }
}

if (plan.tests.length) step("native", () => {
  if (hosted) {
    const status = run("git", ["status", "--porcelain"], true);
    if (status) throw new Error("CI requires a clean source checkout");
  }
  run("cmake", ["--preset", "windows-build-test"]);
  const ctest = ["--test-dir", build, "-C", "Release"];
  const registered = JSON.parse(run("ctest", [...ctest, "--show-only=json-v1"], true)).tests.map(t => t.name);
  checkInventory(registered, nightly.includes(lane) ? inventory : plan.tests);
  if (plan.build.length) run("cmake", ["--build", build, "--config", "Release", "--target", ...plan.build]);
  if (lane === "contracts") step("agent_native", () => npm("tools/agent", "run", "test:native"));
  const junit = join(evidence, "ctest.xml");
  const log = join(evidence, "ctest.log");
  // Never reuse failures from a previous run in the same working tree.
  writeFileSync(junit, "");
  try {
    run("ctest", [...ctest, "-j", "1", "--no-tests=error", "--output-on-failure",
      "-R", "^("+plan.tests.join("|")+")$", "--output-junit", junit, "-O", log]);
  } finally {
    const xml = readFileSync(junit, "utf8");
    const passed = [];
    for (const match of xml.matchAll(/<testcase\s+([^>]+)>/g)) {
      const name = match[1].match(/\bname="([^"]+)"/)?.[1];
      if (/\bstatus="run"/.test(match[1])) passed.push(name);
    }
    for (const test of plan.tests) if (!passed.includes(test)) failures.push(test);
  }
});
if (failures.length) {
  summary("Failed or missing · "+failures.join(", "));
  if (hosted) console.error("::error::Failed or missing · "+failures.join(", "));
  process.exitCode = 1;
} else summary("Selected checks passed.");
