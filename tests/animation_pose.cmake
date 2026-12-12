cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS ASSETCOOK MAHA PLAYER POSE_TEST MAHA_SOURCE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(bundle "${CMAKE_CURRENT_BINARY_DIR}/animation-evidence/${nonce}")
set(project "${bundle}/pose project")
set(fixtures "${MAHA_SOURCE}/tests/fixtures/skinning")
set(reference "${MAHA_SOURCE}/tests/reference/cpu_skin/pose-reference.json")
file(MAKE_DIRECTORY "${bundle}/reports")
message(STATUS "Animation evidence: ${bundle}/reports/pose_palette.json")

function(equal label actual expected)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "${label}: expected ${expected}, got ${actual}")
    endif()
endfunction()

function(run name executable)
    execute_process(COMMAND "${executable}" ${ARGN} OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic
        RESULT_VARIABLE code TIMEOUT 30)
    file(WRITE "${bundle}/${name}.json" "${output}")
    file(WRITE "${bundle}/${name}.log" "${diagnostic}")
    set("${name}" "${output}" PARENT_SCOPE)
    set("${name}_exit" "${code}" PARENT_SCOPE)
endfunction()

function(success label document code)
    string(JSON status ERROR_VARIABLE invalid GET "${document}" status)
    if(NOT code EQUAL 0 OR invalid OR NOT status STREQUAL "succeeded")
        message(FATAL_ERROR "${label} did not succeed (${code}): ${document}")
    endif()
endfunction()

function(preserved label path expected)
    file(SHA256 "${path}" actual)
    equal("${label}" "${actual}" "${expected}")
endfunction()

run(created "${MAHA}" project create "${project}" --preset foundation.primitive --json)
success("Create animation project" "${created}" "${created_exit}")
file(READ "${project}/project.maha.json" project_doc)
string(JSON module_count LENGTH "${project_doc}" modules)
string(JSON project_doc SET "${project_doc}" modules "${module_count}"
    "{\"id\":\"maha.animation\",\"version\":\"0.1.0\"}")
file(WRITE "${project}/project.maha.json" "${project_doc}")
run(graph "${MAHA}" project validate --project "${project}" --json)
success("Resolve animation module" "${graph}" "${graph_exit}")
string(JSON project_graph GET "${graph}" result)
string(FIND "${project_graph}" "\"maha.animation\"" animation_module)
if(animation_module LESS 0)
    message(FATAL_ERROR "Project validation did not select the Animation provider")
endif()

file(COPY "${fixtures}/" DESTINATION "${project}")
file(SHA256 "${project}/pose.gltf" original_source_hash)
file(SHA256 "${project}/pose.bin" original_buffer_hash)
file(SHA256 "${project}/pose.glb" original_glb_hash)
run(cooked "${ASSETCOOK}" cook --project "${project}" --source pose.gltf)
success("Cook animation source" "${cooked}" "${cooked_exit}")
run(embedded "${ASSETCOOK}" cook --project "${project}" --source pose.glb)
success("Cook embedded animation source" "${embedded}" "${embedded_exit}")
string(JSON asset_id GET "${cooked}" result asset_id)
string(JSON artifact GET "${cooked}" result artifact)
string(JSON embedded_asset GET "${embedded}" result artifact)
string(JSON ready GET "${cooked}" result record)
file(SHA256 "${artifact}" original_artifact_hash)
file(SHA256 "${ready}" original_ready_hash)
file(READ "${artifact}" cooked_doc)
file(READ "${embedded_asset}" glb_doc)
foreach(member IN ITEMS animation nodes skins meshes)
    string(JSON external_data GET "${cooked_doc}" "${member}")
    string(JSON embedded_data GET "${glb_doc}" "${member}")
    string(JSON equivalent EQUAL "${external_data}" "${embedded_data}")
    equal("GLTF and GLB match for ${member}" "${equivalent}" ON)
endforeach()

file(READ "${project}/pose.gltf" source_doc)
string(JSON alternate_source SET "${source_doc}" nodes 1 rotation "[0,0,1,0]")
string(JSON alternate_source SET "${alternate_source}" nodes 1 scale "[-1,-1,1]")
file(WRITE "${project}/alternate.gltf" "${alternate_source}")
run(foreign "${ASSETCOOK}" cook --project "${project}" --source alternate.gltf)
success("Cook an independently different skeleton" "${foreign}" "${foreign_exit}")
string(JSON alternate_artifact GET "${foreign}" result artifact)

function(reject_candidate name document expected)
    set(candidate "${project}/${name}.gltf")
    file(WRITE "${candidate}" "${document}")
    file(SHA256 "${candidate}" candidate_hash)
    run("${name}" "${ASSETCOOK}" cook --project "${project}" --source "${candidate}" --id "${asset_id}")
    if(NOT ${name}_exit EQUAL 1)
        message(FATAL_ERROR "${name} cook did not fail: ${${name}}")
    endif()
    string(JSON code GET "${${name}}" code)
    equal("${name} diagnostic" "${code}" "${expected}")
    preserved("${name} preserves candidate source" "${candidate}" "${candidate_hash}")
    preserved("${name} preserves original ready reference" "${ready}" "${original_ready_hash}")
    preserved("${name} preserves original ready bytes" "${artifact}" "${original_artifact_hash}")
endfunction()

string(JSON invalid_interpolation SET "${source_doc}" animations 0 samplers 0 interpolation "\"CUBICSPLINE\"")
string(JSON invalid_interpolation SET "${invalid_interpolation}" animations 0 samplers 0 output 10)
reject_candidate(cubic_spline "${invalid_interpolation}" E_ANIMATION_INTERPOLATION)
string(JSON unknown_interpolation SET "${source_doc}" animations 0 samplers 0 interpolation "\"UNKNOWN\"")
reject_candidate(unknown_interpolation "${unknown_interpolation}" E_ANIMATION_INTERPOLATION)
string(JSON invalid_times SET "${source_doc}" animations 0 samplers 0 input 11)
reject_candidate(unsorted_times "${invalid_times}" E_ANIMATION_DATA)
string(JSON weightless SET "${source_doc}" buffers 0 uri "\"invalid-weight.bin\"")
reject_candidate(invalid_skin_weights "${weightless}" E_ASSET_SKIN)

preserved("Original GLTF source preserved" "${project}/pose.gltf" "${original_source_hash}")
preserved("Original buffer source preserved" "${project}/pose.bin" "${original_buffer_hash}")
preserved("Original GLB source preserved" "${project}/pose.glb" "${original_glb_hash}")
run(cpu "${POSE_TEST}" "${artifact}" "${alternate_artifact}" "${reference}")
if(NOT cpu_exit EQUAL 0)
    file(READ "${bundle}/cpu.log" cpu_diagnostic)
    message(FATAL_ERROR "Native pose check failed: ${cpu_diagnostic}")
endif()
string(JSON calculated_clip GET "${cpu}" clip)
equal("Native verified exact cooked clip" "${calculated_clip}" "attack-and-step")

execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${MAHA_SOURCE}" RESULT_VARIABLE git_exit
    OUTPUT_VARIABLE source_revision OUTPUT_STRIP_TRAILING_WHITESPACE)
equal("Source revision query" "${git_exit}" 0)
execute_process(COMMAND git status --porcelain WORKING_DIRECTORY "${MAHA_SOURCE}" RESULT_VARIABLE git_exit
    OUTPUT_VARIABLE git_status OUTPUT_STRIP_TRAILING_WHITESPACE)
equal("Source status query" "${git_exit}" 0)
set(source_dirty false)
if(NOT git_status STREQUAL "")
    set(source_dirty true)
endif()
file(SHA256 "${PLAYER}" player_hash)
file(SHA256 "${ASSETCOOK}" cook_hash)
file(SHA256 "${POSE_TEST}" pose_binary_hash)
file(RELATIVE_PATH cooked_asset "${bundle}" "${artifact}")
file(COPY_FILE "${reference}" "${bundle}/cpu-reference.json")

set(report "{
  \"schema_version\": 1,
  \"ticket\": \"MACH-65\",
  \"test\": \"T-M2-05\",
  \"status\": \"passed\",
  \"source_revision\": \"${source_revision}\",
  \"source_dirty\": ${source_dirty},
  \"engine_build_id\": \"${player_hash}\",
  \"assetcook_build_id\": \"${cook_hash}\",
  \"native_pose_test_id\": \"${pose_binary_hash}\",
  \"target\": \"windows-x64\",
  \"runner\": \"CTest animation_pose_palette / CMake ${CMAKE_VERSION}\",
  \"host\": \"${CMAKE_HOST_SYSTEM_NAME}\",
  \"selected_module_graph\": ${project_graph},
  \"native_cpu_pose\": ${cpu},
  \"checks\": {
    \"gltf_glb_clip_and_skeleton_equivalence\": \"passed\", \"native_cpu_pose_palette\": \"passed\",
    \"invalid_skin_weight_preserved_ready_asset\": \"passed\", \"unsupported_interpolation_preserved_ready_asset\": \"passed\",
    \"invalid_timestamps_preserved_ready_asset\": \"passed\", \"sources_unchanged\": \"passed\"
  },
  \"artifacts\": {\"asset\": \"${cooked_asset}\", \"cpu_reference\": \"cpu-reference.json\", \"cpu_measured\": \"cpu.json\"}
}
")
file(WRITE "${bundle}/reports/pose_palette.json" "${report}")
