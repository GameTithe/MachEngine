cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/dx12_test.cmake")

foreach(required IN ITEMS ASSETCOOK MAHA MAHA_SOURCE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(evidence "${CMAKE_CURRENT_BINARY_DIR}/render-asset-player/${nonce}")
set(project "${evidence}/cooked mesh project")
file(MAKE_DIRECTORY "${evidence}")

function(run_tool label tool)
    execute_process(COMMAND "${tool}" ${ARGN} OUTPUT_VARIABLE response ERROR_VARIABLE diagnostics
        RESULT_VARIABLE code TIMEOUT 320)
    file(WRITE "${evidence}/${label}.json" "${response}")
    file(WRITE "${evidence}/${label}.log" "${diagnostics}")
    if(NOT code STREQUAL "0")
        message(FATAL_ERROR "${label} failed (${code}).\n${response}\n${diagnostics}")
    endif()
    string(JSON status GET "${response}" status)
    if(NOT status STREQUAL "succeeded")
        message(FATAL_ERROR "${label} did not succeed.\n${response}")
    endif()
    set(${label} "${response}" PARENT_SCOPE)
endfunction()

file(READ "${MAHA_SOURCE}/presets/foundation.primitive.preset.json" preset)
string(JSON modules_length LENGTH "${preset}" modules)
string(JSON preset SET "${preset}" modules "${modules_length}" "{\"id\":\"maha.animation\",\"version\":\"0.1.0\"}")
file(WRITE "${evidence}/animated.preset.json" "${preset}\n")
run_tool(created "${MAHA}" project create "${project}" --preset "${evidence}/animated.preset.json" --json)
file(COPY "${MAHA_SOURCE}/tests/fixtures/assets/" DESTINATION "${project}")
run_tool(cooked "${ASSETCOOK}" cook --project "${project}" --source triangle.gltf --variants variants.json)
string(JSON id GET "${cooked}" result asset_id)
file(WRITE "${project}/primitive.scene.json" "{
  \"schema_version\": 1,
  \"camera\": {\"eye\": [-5, -8, 5], \"direction\": [1, 1, -0.24], \"up\": [0, 0, 1],
                \"fov_degrees\": 60, \"near\": 0.1, \"far\": 200},
  \"entities\": [{
    \"id\": \"66000000-0000-4000-8000-000000000001\",
    \"parent\": null,
    \"components\": {
      \"transform\": {\"translation\": [0, 0, 0], \"rotation\": [0, 0, 0, 1], \"scale\": [1, 1, 1]},
      \"mesh_renderer\": {\"asset_id\": \"${id}\", \"color\": [1, 1, 1, 1]}
    }
  }]
}\n")
run_tool(resolved "${MAHA}" modules resolve --project "${project}" --json)
run_tool(built "${MAHA}" build --project "${project}" --json)
run_tool(rendered "${MAHA}" run --project "${project}" --headless --ticks 2 --gpu-debug ${test_dx12_args}
    --capture "${evidence}/cooked-mesh.bmp" --json)

string(JSON capture_tick GET "${rendered}" result capture_tick)
string(JSON debug_errors GET "${rendered}" result gpu errors)
string(JSON frames GET "${rendered}" result gpu shared_scene frames)
string(JSON skinned_draws GET "${rendered}" result gpu shared_scene skinned_draws)
string(JSON pso_generation GET "${rendered}" result gpu shared_scene pipeline_generation)
string(JSON packets LENGTH "${rendered}" result render_snapshot mesh_draws)
string(JSON skin_joints GET "${rendered}" result render_snapshot mesh_draws 0 palette_joints)
string(JSON rigid_joints GET "${rendered}" result render_snapshot mesh_draws 2 palette_joints)
string(JSON skin_x GET "${rendered}" result render_snapshot mesh_draws 0 world 3 0)
string(JSON rigid_x GET "${rendered}" result render_snapshot mesh_draws 2 world 3 0)
if(NOT capture_tick EQUAL 2 OR NOT debug_errors EQUAL 0 OR NOT frames EQUAL 2
    OR skinned_draws LESS 4 OR pso_generation LESS 1 OR NOT packets EQUAL 4
    OR NOT skin_joints EQUAL 2 OR NOT rigid_joints EQUAL 0 OR NOT skin_x EQUAL 0 OR NOT rigid_x EQUAL 4
    OR NOT EXISTS "${evidence}/cooked-mesh.bmp")
    message(FATAL_ERROR "Static and skinned cooked meshes did not reach the actual renderer.\n${rendered}")
endif()

string(JSON asset_path GET "${cooked}" result artifact)
string(JSON record_path GET "${cooked}" result record)
file(READ "${asset_path}" metadata)
string(JSON legacy_asset REMOVE "${metadata}" animation)
file(WRITE "${asset_path}" "${legacy_asset}\n")
execute_process(COMMAND "${MAHA}" run --project "${project}" --headless --ticks 1 --json
    OUTPUT_VARIABLE corrupt RESULT_VARIABLE corrupt_exit TIMEOUT 30)
string(JSON corrupt_code GET "${corrupt}" diagnostics 0 code)
if(NOT corrupt_exit STREQUAL "1" OR NOT corrupt_code STREQUAL "E_ASSET_CACHE")
    message(FATAL_ERROR "A mismatched cooked asset hash was accepted.\n${corrupt}")
endif()
file(SHA256 "${asset_path}" legacy_hash)
file(READ "${record_path}" ready_record)
string(JSON legacy_record SET "${ready_record}" asset_sha256 "\"${legacy_hash}\"")
file(WRITE "${record_path}" "${legacy_record}\n")
run_tool(legacy "${MAHA}" run --project "${project}" --headless --ticks 1 --gpu-debug ${test_dx12_args}
    --capture "${evidence}/legacy-bind-pose.bmp" --json)
string(JSON legacy_joints GET "${legacy}" result render_snapshot mesh_draws 0 palette_joints)
string(JSON legacy_errors GET "${legacy}" result gpu errors)
if(NOT legacy_joints EQUAL 2 OR NOT legacy_errors EQUAL 0)
    message(FATAL_ERROR "The earlier cooked skin no longer renders its bind pose.\n${legacy}")
endif()
message(STATUS "Cooked mesh Player evidence: ${evidence}/rendered.json")
