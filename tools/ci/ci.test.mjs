import { test } from "node:test";
import { readFileSync, readdirSync } from "node:fs";
import assert from "node:assert/strict";
import { checkInventory, inventory, nightly, select, hardware, sourceTests } from "./plan.mjs";
import { report } from "./report.mjs";

test("nightly lanes partition the inventory and never drop missing tools", () => {
  const all = nightly.flatMap(name => select(name).tests);
  assert.equal(all.length, 65);
  assert.equal(new Set(all).size, all.length);
  assert.deepEqual(all, inventory);
  assert.throws(() => checkInventory(all.filter(n => n !== "studio_asset_worker"), inventory), /studio_asset_worker/);
  assert.throws(() => checkInventory([...all, "surprise"], inventory), /surprise/);
});
test("local scope includes only relevant checks, PR always includes core", () => {
  assert.deepEqual(select("local", ["README.md"]).tests, []);
  for (const name of ["native_game_commands","native_game_content","studio_setup"])
    assert.ok(select("local", ["apps/player/game_content.cpp"]).tests.includes(name));
  assert.ok(select("pr", ["engine/script/number_rule.cpp"]).tests.includes("luau_number_rule"));
  assert.deepEqual(select("local", ["tools/ci/report.mjs"]).tests, []);
  assert.equal(select("local", ["tools/ci/report.mjs"]).checks, true);
  assert.ok(select("local", ["apps/studio/editor.cpp"]).tests.includes("studio_setup"));
  assert.ok(select("local", ["tools/studio-agent/wiki.ts"]).agents);
  assert.ok(select("pr").tests.includes("module_resolver"));
  assert.ok(select("pr", ["engine/modules/host.cpp"]).tests.includes("studio_contributed_settings"));
  assert.ok(select("pr", ["shaders/main.hlsl"]).tests.includes("dx12_renderer_hardware"));
  assert.ok(select("pr", ["CMakeLists.txt"]).tests.includes("studio_authoring"));
  assert.ok(!select("pr", hardware.map(n => "tests/"+n+".mjs")).tests.some(n => hardware.includes(n)));
  assert.throws(() => select("typo"));
});
test("source names resolve to their registered CTest even when target names differ", () => {
  for (const lane of ["local", "pr"]) {
    assert.ok(select(lane, ["tests/assetdb.cmake"]).tests.includes("asset_db"));
    assert.ok(select(lane, ["tests/viewport_tests.cpp"]).build.includes("studio_viewport_tests"));
  }
  assert.deepEqual(select("local", ["tests/assetcook.cmake"]).tests, ["asset_cook"]);
  assert.deepEqual(select("local", ["tests/character_player_cli.cmake"]).tests, ["character_player_cli","camera_player_cli"]);
  assert.deepEqual(select("local", ["tests/compatibility/run.cmake"]).tests, ["arena_compatibility"]);
  assert.ok(!select("pr", ["tests/studio_session.mjs"]).tests.includes("studio_wiki"));
});
test("shared DX12 helpers cover consumers including both camera and character profiles", () => {
  const hpp = select("local", ["tests/dx12_test.hpp"]);
  for (const name of ["pbr_reference","studio_setup","studio_contributed_settings","studio_model_preview_dx12",
                      "dx12_gpu_skin_parity","dx12_renderer_hardware","dx12_vfx_hardware","studio_native"])
    assert.ok(hpp.tests.includes(name), name);
  const cmake = select("local", ["tests/dx12_test.cmake"]);
  for (const name of ["commands_cli","character_player_cli","camera_player_cli","profile_transitions",
                      "arena_compatibility","luau_arena_rounds","toon_reference","render_asset_player"])
    assert.ok(cmake.tests.includes(name), name);
  for (const dir of ["tests","tests/compatibility"]) {
    for (const file of readdirSync(dir)) {
      if (!/\.(cpp|cmake)$/.test(file)) continue;
      const path = dir + "/" + file;
      if (!readFileSync(path, "utf8").includes("dx12_test.")) continue;
      const plan = file.endsWith(".cpp") ? hpp : cmake;
      const consumers = sourceTests(path.slice(6));
      assert.ok(consumers.length, path + " is not mapped");
      for (const name of consumers) assert.ok(plan.tests.includes(name), path + " needs " + name);
    }
  }
});
const ctx = { eventName:"schedule", ref:"refs/heads/main", sha:"b".repeat(40), runId:42,
  repo:{owner:"GameTithe",repo:"MachEngine"} };
function fixture() {
  const user = {login:"github-actions[bot]"};
  const open = [], comments = [];
  const jobs = [{name:"Test gpu",conclusion:"failure",steps:[{name:"Run selected tests",conclusion:"failure"}]}];
  const api = {paginate: async (fn,args) => fn(args), rest: {
    issues: {
      listForRepo: () => open,
      listComments: t => comments.filter(c => c.issue_number === t.issue_number),
      create: data => { open.push({...data,user,number:99}); return {data:open[0]}; },
      createComment: c => { comments.push({...c,user}); return {data:{html_url:"https://github.com/example"}}; },
      update: data => Object.assign(open[0],data),
    },
    actions:{listJobsForWorkflowRun: () => jobs},
    repos:{getBranch: () => ({data:{commit:{sha:ctx.sha}}}),
      listPullRequestsAssociatedWithCommit: () => ({data:[{number:23, base:{ref:"main"}, merged_at:"today", merge_commit_sha:ctx.sha}]})},
  }};
  return {api,open,comments,jobs};
}
test("failure requests one fix on the merged PR, never closes a GPU incident on WARP alone",async () => {
  const {api,open,comments} = fixture();
  await report(api,ctx,true,true);
  await report(api,ctx,true,true);
  assert.equal(open.length,1);
  assert.equal(comments.filter(c=>c.body.startsWith("@codex")).length,1);
  assert.equal(comments[0].issue_number,23);
  await report(api,ctx,false,false);
  assert.notEqual(open[0].state,"closed");
  await report(api,ctx,false,true);
  assert.equal(open[0].state,"closed");
});
test("never dispatch on PR, infrastructure failure or outdated revision",async () => {
  const {api,open,comments,jobs} = fixture();
  await assert.rejects(report(api,{...ctx,eventName:"pull_request"},true,false));
  await report(api,{...ctx,sha:"a".repeat(40)},true,false);
  jobs[0].steps[0].name="Prepare test dependencies";
  await report(api,ctx,true,true);
  assert.equal(open.length,1);
  assert.equal(comments.length,0);
});
