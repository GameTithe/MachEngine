// Keep the default Windows inventory explicit. Missing optional tools must not turn a nightly green.
const words = text => text.trim().split(/\s+/).filter(Boolean);
const groups = {
  contracts: {
    build_smoke: "maha_build_smoke", kernel_contracts: "kernel_tests",
    module_catalog: "catalog_tests", module_resolver: "resolver_tests",
    module_host_lifecycle: "module_host_tests", module_registry_generator: "",
    change_journal: "journal_tests", world_assets: "world_tests", native_game_commands: "native_game_tests",
    win32_platform_contracts: "platform_tests", player_timing: "player_timing_tests",
    action_control_replay: "input_tests", jolt_physics_queries: "physics_query_tests",
    jolt_character_motor: "character_motor_tests", first_person_camera: "first_person_tests",
    third_person_camera: "third_person_camera_tests", top_down_camera: "top_down_camera_tests",
    character_presentation_contracts: "character_presentation_tests",
    luau_lifecycle: "luau_tests", luau_number_rule: "number_rule_tests", navigation_grid_luau: "navigation_grid_tests",
    asset_cook: "maha assetcook maha_foundation_player", asset_db: "maha",
    animation_pose_palette: "maha assetcook maha_foundation_player animation_pose_tests",
    vfx_catalog: "vfx_catalog_tests", render_graph_contracts: "render_graph_tests",
    dx12_vfx_hardware: "dx12_vfx_tests", dx12_renderer_hardware: "dx12_renderer_tests",
    dx12_scene_graph_hardware: "dx12_renderer_tests",
    dx12_gpu_skin_parity: "maha assetcook gpu_skin_parity_tests",
    editor_authoring: "maha", studio_game_project: "studio_game_project_tests", native_game_content: "game_content_tests",
    studio_save: "studio_save_tests", studio_character_authoring: "studio_character_tests",
    studio_authoring: "maha studio_viewport_tests studio_prefab_tests",
    studio_asset_studio_ui: "asset_studio_ui_tests", studio_asset_worker: "",
    studio_model_preview_dx12: "model_preview_tests",
    studio_setup: "studio_setup_tests", studio_contributed_settings: "studio_setup_tests",
  },
  player: {
    character_player_cli: "maha", camera_player_cli: "maha",
    character_presentation_player: "maha assetcook", render_asset_player: "maha assetcook",
    pbr_reference: "maha ibl_cook pbr_reference_tests",
    toon_reference: "maha assetcook dx12_renderer_tests",
  },
  gameplay: {
    commands_cli: "maha", script_editor: "maha", luau_melee_combat: "maha assetcook combat_melee_tests",
    luau_arena_rounds: "maha assetcook", studio_prefab_dx12: "maha", studio_module_fields: "maha",
  },
  editor: {
    studio_asset_studio: "MachStudio maha", studio_asset_reimport: "MachStudio maha",
    studio_prefab_overrides: "MachStudio maha",
  },
  transitions: { profile_transitions: "maha assetcook" },
  compatibility: {
    arena_compatibility: "maha assetcook navigation_grid_tests third_person_camera_tests dx12_renderer_tests animation_pose_tests combat_melee_tests",
  },
  gpu: {
    studio_native: "MachStudio maha", studio_parity: "MachStudio maha", studio_verification: "maha",
    studio_jobs: "MachStudio maha", studio_persistence: "MachStudio maha", studio_wiki: "MachStudio maha",
    studio_play_dx12: "play_session_tests",
  },
};

const targets = Object.assign({}, ...Object.values(groups));
export const inventory = Object.keys(targets);
export const nightly = Object.keys(groups);
export const hardware = Object.keys(groups.gpu);
const core = "build_smoke kernel_contracts module_catalog module_host_lifecycle module_resolver module_registry_generator change_journal world_assets render_graph_contracts studio_game_project studio_save";
const render = "render_graph_contracts dx12_renderer_hardware dx12_scene_graph_hardware dx12_gpu_skin_parity dx12_vfx_hardware";
const modules = "module_catalog module_resolver module_registry_generator module_host_lifecycle studio_contributed_settings";
const studio = "studio_game_project studio_setup studio_authoring studio_save";
// Shared fixtures and sources whose file stem differs from their CTest or executable.
const sources = {
  "animation_pose.cmake":"animation_pose_palette", "arena_rounds.cmake":"luau_arena_rounds",
  "assetcook.cmake":"asset_cook", "assetdb.cmake":"asset_db", "asset_studio_ui.cpp":"studio_asset_studio_ui",
  "authoring.mjs":"editor_authoring", "character_player_cli.cmake":"character_player_cli camera_player_cli",
  "character_settings.mjs":"studio_module_fields", "interaction_settings.mjs":"studio_module_fields",
  "combat_melee.cmake":"luau_melee_combat", "gpu_skin_parity.cmake":"dx12_gpu_skin_parity",
  "model_preview.cpp":"studio_model_preview_dx12", "prefab_cli.cmake":"studio_prefab_dx12",
  "prefab_tests.cpp":"studio_authoring", "viewport_tests.cpp":"studio_authoring",
  "studio_character.cpp":"studio_character_authoring", "studio_play.cpp":"studio_play_dx12",
  "studio_setup.cpp":"studio_setup studio_contributed_settings", "save_fixture.hpp":"studio_save studio_play_dx12",
  "studio_session.mjs":"studio_asset_studio studio_jobs studio_persistence studio_wiki",
  "dx12_test.cmake": "luau_arena_rounds character_player_cli camera_player_cli character_presentation_player " +
    "luau_melee_combat commands_cli arena_compatibility pbr_reference studio_prefab_dx12 profile_transitions " +
    "render_asset_player script_editor toon_reference",
  "dx12_test.hpp": render + " studio_model_preview_dx12 studio_setup studio_contributed_settings " +
    "pbr_reference toon_reference arena_compatibility " +
    inventory.filter(name => words(targets[name]).includes("MachStudio")).join(" "),
};
const rules = [
  [/^(?:engine\/(?:kernel|platform|contracts)|apps\/player)/, "kernel_contracts win32_platform_contracts player_timing build_smoke"],
  [/^(?:engine\/(?:camera|input)|modules\/maha\.(?:aim|input|control|camera))/, "action_control_replay first_person_camera third_person_camera top_down_camera"],
  [/^(?:engine\/(?:world|assets)|modules\/maha\.(?:assets|animation|world|presentation)|tools\/assetcook)/, "world_assets asset_cook asset_db animation_pose_palette character_presentation_contracts"],
  [/^modules\/maha\.(?:move|physics)/, "jolt_physics_queries jolt_character_motor"],
  [/^(?:engine\/script|modules\/(?:maha\.(?:navigation|combat|ai|script|interaction)|game\.))/, "luau_lifecycle luau_number_rule navigation_grid_luau editor_authoring"],
  [/^(?:engine\/(?:commands|save)|apps\/cli)/, "change_journal studio_save editor_authoring studio_authoring native_game_commands"],
  [/^(?:apps\/player\/(?:native_studio|game_content|asset_render_session)|engine\/commands\/native_game|apps\/studio\/native_settings)/, "native_game_commands native_game_content studio_setup"],
  [/^(?:apps\/studio|tests\/studio)/, studio],
  [/^(?:tools\/character|apps\/studio\/.*asset)/, "studio_asset_worker studio_asset_studio_ui studio_character_authoring"],
  [/^(?:engine\/vfx|tools\/vfx)/, "vfx_catalog dx12_vfx_hardware"],
  [/^(?:tools\/creative|tools\/studio-agent|tools\/agent)/, "editor_authoring"],
  [/^(?:engine\/render|modules\/maha\.render|shaders\/|tools\/ibl_cook|tests\/(?:dx12|gpu_skin|render_graph|model_preview|pbr_reference|toon_reference))/, render],
  [/^(?:engine\/modules|modules\/|presets\/|schemas\/|tools\/module_registry|tests\/(?:module|catalog|resolver))/, modules],
  [/(?:^|\/)(?:CMakeLists\.txt|CMakePresets\.json|toolchain\.lock\.json)$|^cmake\//, core+" "+modules+" "+render],
];

export function sourceTests(source) {
  if (source.startsWith("compatibility/")) return ["arena_compatibility"];
  if (Object.hasOwn(sources, source)) return words(sources[source]);
  const stem = source.replace(/\.[^.]+$/, "");
  return inventory.filter(name => stem === name ||
    (source.endsWith(".cpp") && name !== "arena_compatibility" && words(targets[name]).includes(stem)));
}

export function select(lane, paths = []) {
  const tests = new Set();
  const add = names => words(names).forEach(name => tests.add(name));
  const local = lane === "local";
  const pr = lane === "pr";
  let agents = pr || lane === "contracts";
  let checks = agents;
  if (pr) add(core);
  if (Object.hasOwn(groups, lane)) {
    Object.keys(groups[lane]).forEach(name => tests.add(name));
  } else if (local || pr) {
    for (const file of paths) {
      if (/\.(?:md|pdf)$/i.test(file) || !file) continue;
      if (/^(?:\.github\/|tools\/ci\/)/.test(file)) { checks = true; continue; }
      if (/^(?:tools\/(?:agent|studio-agent|creative)|apps\/studio\/.*(?:wiki|assistant))/.test(file)) agents = true;
      let matched = false;
      for (const [pattern, names] of rules) {
        if (pattern.test(file)) { add(names); matched = true; }
      }
      if (/^tests\//.test(file)) {
        for (const name of sourceTests(file.slice(6))) {
          if (local || Object.hasOwn(groups.contracts, name) || Object.hasOwn(groups.editor, name)) tests.add(name);
          matched = true;
        }
      }
      if (!matched) add("build_smoke kernel_contracts module_catalog");
      if (pr && /^(?:engine\/modules\/|tools\/module_registry\/|apps\/player\/|CMakeLists\.txt|CMakePresets\.json|toolchain\.lock\.json)/.test(file))
        add("editor_authoring studio_authoring");
      if (pr && /^(?:modules\/maha\.render\.pbr|shaders\/.*pbr)/.test(file)) add("pbr_reference");
      if (pr && /^(?:modules\/maha\.render\.toon|shaders\/.*toon)/.test(file)) add("toon_reference");
    }
  } else throw new Error("Unknown test lane: " + lane);
  for (const name of tests) if (!Object.hasOwn(targets, name)) throw new Error("Unknown test: " + name);
  return { tests: [...tests], build: [...new Set([...tests].flatMap(name => words(targets[name])))], agents, checks };
}

export function checkInventory(names, expected) {
  const missing = expected.filter(name => !names.includes(name));
  if (missing.length) throw new Error("Missing CTest registration: " + missing.join(", "));
  const unknown = names.filter(name => !inventory.includes(name) && name !== "vfx_session");
  if (unknown.length) throw new Error("Assign new tests to a nightly group in tools/ci/plan.mjs: " + unknown.join(", "));
}
