cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/dx12_test.cmake")

foreach(required IN ITEMS PBR_TEST IBL_COOK MAHA_CLI MAHA_SOURCE BUILD_CONFIGURATION)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(bundle "${CMAKE_CURRENT_BINARY_DIR}/pbr-evidence/${nonce}")
set(project "${bundle}/pbr project")
set(fixtures "${MAHA_SOURCE}/tests/fixtures/pbr_chart")
file(MAKE_DIRECTORY "${bundle}/reports")
file(COPY "${fixtures}/room.json" "${fixtures}/materials.json" DESTINATION "${bundle}")
message(STATUS "PBR reference evidence: ${bundle}/reports/pbr_reference.json")

function(call label tool expected)
    execute_process(COMMAND "${tool}" ${ARGN} OUTPUT_VARIABLE response ERROR_VARIABLE diagnostic
        RESULT_VARIABLE code TIMEOUT 290)
    file(WRITE "${bundle}/${label}.json" "${response}")
    file(WRITE "${bundle}/${label}.log" "${diagnostic}")
    if(NOT code STREQUAL expected)
        message(FATAL_ERROR "${label} expected ${expected}, got ${code}.\n${response}\n${diagnostic}")
    endif()
    set(${label} "${response}" PARENT_SCOPE)
endfunction()

function(expect document expected)
    string(JSON actual GET "${document}" ${ARGN})
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "Expected ${ARGN} = ${expected}, got ${actual}.\n${document}")
    endif()
endfunction()

call(cooked "${IBL_COOK}" 0 cook --source "${bundle}/room.json" --cache "${bundle}/cooked")
expect("${cooked}" succeeded status)
expect("${cooked}" OFF result cache_hit)
string(JSON artifact GET "${cooked}" result artifact)
string(JSON key GET "${cooked}" result cache_key)
file(SHA256 "${artifact}" ibl_artifact_sha256)
call(cached "${IBL_COOK}" 0 cook --source "${bundle}/room.json" --cache "${bundle}/cooked")
expect("${cached}" ON result cache_hit)
expect("${cached}" "${key}" result cache_key)
file(SHA256 "${artifact}" cache_hit_sha256)
if(NOT ibl_artifact_sha256 STREQUAL cache_hit_sha256)
    message(FATAL_ERROR "IBL cache hit changed the artifact")
endif()
call(chart "${PBR_TEST}" 0 "${bundle}/materials.json" "${bundle}/room.json" "${artifact}" "${bundle}")
expect("${chart}" passed status)
expect("${chart}" 0 gpu errors)

file(READ "${MAHA_SOURCE}/presets/foundation.primitive.preset.json" preset)
string(JSON count LENGTH "${preset}" modules)
string(JSON preset SET "${preset}" modules "${count}" "{\"id\":\"maha.render.pbr\",\"version\":\"0.1.0\"}")
string(JSON preset SET "${preset}" bindings render.style "\"maha.render.pbr\"")
string(JSON preset SET "${preset}" settings pbr "{\"ibl\":\"lighting/room.json\",\"light_lux\":3.0}")
file(WRITE "${bundle}/pbr.preset.json" "${preset}\n")
call(created "${MAHA_CLI}" 0 project create "${project}" --preset "${bundle}/pbr.preset.json" --json)
file(MAKE_DIRECTORY "${project}/lighting")
file(COPY_FILE "${artifact}" "${project}/lighting/room.json")
call(graph "${MAHA_CLI}" 0 modules resolve --project "${project}" --json)
expect("${graph}" maha.render.pbr result bindings render.style provider)
call(built "${MAHA_CLI}" 0 build --project "${project}" --json)
call(player "${MAHA_CLI}" 0 run --project "${project}" --headless --ticks 2 --gpu-debug ${test_dx12_args} --capture "${bundle}/pbr-player.bmp" --json)
expect("${player}" succeeded status)
expect("${player}" 2 result capture_tick)
expect("${player}" 0 result gpu errors)
expect("${player}" 2 result gpu shared_scene frames)
expect("${player}" maha.render.pbr result render_style provider)
expect("${player}" "${key}" result render_style ibl_key)
string(JSON registered GET "${player}" result registered_modules)
if(NOT registered MATCHES "maha\\.render\\.pbr")
    message(FATAL_ERROR "PBR package was not registered in the built Player.\n${player}")
endif()
file(SHA256 "${bundle}/pbr-player.bmp" player_capture_hash)
file(SHA256 "${project}/.maha/build.json" player_receipt_hash)

file(RENAME "${project}/lighting/room.json" "${project}/lighting/room.saved.json")
call(missing_build "${MAHA_CLI}" 1 build --project "${project}" --json)
expect("${missing_build}" E_PBR_IBL_MISSING diagnostics 0 code)
file(SHA256 "${project}/.maha/build.json" preserved_receipt_hash)
if(NOT player_receipt_hash STREQUAL preserved_receipt_hash)
    message(FATAL_ERROR "A build with missing IBL replaced the previous good receipt")
endif()
call(missing "${MAHA_CLI}" 1 run --project "${project}" --headless --ticks 1 --gpu-debug ${test_dx12_args} --capture "${bundle}/missing-player.bmp" --json)
expect("${missing}" E_PROCESS diagnostics 0 code)
string(JSON missing_log GET "${missing}" diagnostics 0 path)
file(READ "${missing_log}" player_diagnostic)
if(NOT player_diagnostic MATCHES "room[.]json" OR NOT player_diagnostic MATCHES "Configured IBL is unavailable")
    message(FATAL_ERROR "Player failed without diagnosing the missing IBL.\n${player_diagnostic}")
endif()
file(WRITE "${bundle}/missing-player.log" "${player_diagnostic}")
file(RENAME "${project}/lighting/room.saved.json" "${project}/lighting/room.json")
if(EXISTS "${bundle}/missing-player.bmp")
    message(FATAL_ERROR "Player produced a capture without its configured IBL")
endif()
call(restored "${MAHA_CLI}" 0 run --project "${project}" --headless --ticks 2 --gpu-debug ${test_dx12_args} --capture "${bundle}/restored-player.bmp" --json)
file(SHA256 "${bundle}/restored-player.bmp" restored_capture_hash)
if(NOT player_capture_hash STREQUAL restored_capture_hash)
    message(FATAL_ERROR "Player did not reproduce its previous capture after restoring the cooked IBL")
endif()

execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${MAHA_SOURCE}"
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE source_revision OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND git status --porcelain WORKING_DIRECTORY "${MAHA_SOURCE}"
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE source_status OUTPUT_STRIP_TRAILING_WHITESPACE)
set(source_dirty false)
if(NOT source_status STREQUAL "")
    set(source_dirty true)
endif()
file(SHA256 "${PBR_TEST}" chart_build_sha256)
file(SHA256 "${IBL_COOK}" ibl_cook_build_sha256)
file(SHA256 "${MAHA_SOURCE}/toolchain.lock.json" toolchain_sha256)
file(SHA256 "${bundle}/materials.json" chart_sha256)
file(RELATIVE_PATH relative_ibl "${bundle}" "${artifact}")
string(JSON engine_build_id GET "${built}" result engine_build_id)
string(JSON selected GET "${graph}" result)
string(JSON player_gpu GET "${player}" result gpu)
file(WRITE "${bundle}/reports/pbr_reference.json" "{
  \"schema_version\": 1,
  \"ticket\": \"MACH-69\",
  \"test\": \"T-M2-07\",
  \"status\": \"passed\",
  \"source_revision\": \"${source_revision}\",
  \"source_dirty\": ${source_dirty},
  \"engine_build_id\": \"${engine_build_id}\",
  \"build_configuration\": \"${BUILD_CONFIGURATION}\",
  \"target\": \"windows-x64\",
  \"runner\": \"CTest pbr_reference / CMake ${CMAKE_VERSION}\",
  \"selected_module_graph\": ${selected},
  \"native_player_gpu\": ${player_gpu},
  \"measurement\": ${chart},
  \"artifact_sha256\": {
    \"gpu_chart_build\": \"${chart_build_sha256}\",
    \"ibl_cook_build\": \"${ibl_cook_build_sha256}\",
    \"toolchain_lock\": \"${toolchain_sha256}\",
    \"chart_fixture\": \"${chart_sha256}\",
    \"ibl_artifact\": \"${ibl_artifact_sha256}\",
    \"preserved_build_receipt\": \"${preserved_receipt_hash}\",
    \"player_capture\": \"${player_capture_hash}\",
    \"restored_player_capture\": \"${restored_capture_hash}\"
  },
  \"artifacts\": {
    \"ibl\": \"${relative_ibl}\",
    \"native_player\": [\"player.json\", \"pbr-player.bmp\", \"missing_build.json\", \"missing.json\", \"missing-player.log\", \"restored.json\", \"restored-player.bmp\"],
    \"charts\": [\"direct-chart.bmp\", \"ibl-chart.bmp\", \"exposure-chart.bmp\", \"retained-chart.bmp\"],
    \"shadows\": [\"light-without-blocker.bmp\", \"light-with-blocker.bmp\"]
  }
}
")
