cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS ASSETCOOK MAHA GPU_TEST MAHA_SOURCE BUILD_CONFIGURATION)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(bundle "${CMAKE_CURRENT_BINARY_DIR}/gpu-skin-evidence/${nonce}")
set(project "${bundle}/skin fixture")
set(fixtures "${MAHA_SOURCE}/tests/fixtures/skinning")
set(reference "${MAHA_SOURCE}/tests/reference/cpu_skin/pose-reference.json")
file(MAKE_DIRECTORY "${bundle}/reports")

function(run_tool label tool)
    execute_process(COMMAND "${tool}" ${ARGN} OUTPUT_VARIABLE response ERROR_VARIABLE diagnostics
        RESULT_VARIABLE code TIMEOUT 65)
    file(WRITE "${bundle}/${label}.json" "${response}")
    file(WRITE "${bundle}/${label}.log" "${diagnostics}")
    if(NOT code STREQUAL "0")
        message(FATAL_ERROR "${label} failed (${code}).\n${response}\n${diagnostics}")
    endif()
    set(${label} "${response}" PARENT_SCOPE)
endfunction()

run_tool(created "${MAHA}" project create "${project}" --preset foundation.primitive --json)
file(READ "${project}/project.maha.json" manifest)
string(JSON module_count LENGTH "${manifest}" modules)
string(JSON manifest SET "${manifest}" modules "${module_count}"
    "{\"id\":\"maha.animation\",\"version\":\"0.1.0\"}")
file(WRITE "${project}/project.maha.json" "${manifest}")
run_tool(graph "${MAHA}" modules resolve --project "${project}" --json)
string(JSON selected GET "${graph}" result)

file(COPY "${fixtures}/pose.gltf" "${fixtures}/pose.bin" DESTINATION "${project}")
file(SHA256 "${project}/pose.gltf" fixture_hash)
file(SHA256 "${project}/pose.bin" fixture_buffer_hash)
file(COPY_FILE "${reference}" "${bundle}/cpu-reference.json")
file(SHA256 "${bundle}/cpu-reference.json" reference_hash)
run_tool(cook "${ASSETCOOK}" cook --project "${project}" --source pose.gltf)
string(JSON asset_id GET "${cook}" result asset_id)
string(JSON cooked_asset GET "${cook}" result artifact)
file(RELATIVE_PATH cooked_path "${bundle}" "${cooked_asset}")
run_tool(gpu "${GPU_TEST}" "${project}" "${asset_id}" "${bundle}/cpu-reference.json" "${bundle}")
string(JSON status GET "${gpu}" status)
string(JSON max_error GET "${gpu}" max_error_m)
string(JSON adapter_errors GET "${gpu}" gpu error_corruption_count)
string(JSON frame_count LENGTH "${gpu}" frames)
if(NOT status STREQUAL "passed" OR max_error GREATER 0.0001 OR NOT adapter_errors EQUAL 0 OR NOT frame_count EQUAL 3)
    message(FATAL_ERROR "GPU parity did not satisfy T-M2-06.\n${gpu}")
endif()

execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${MAHA_SOURCE}"
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE source_revision OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND git status --porcelain WORKING_DIRECTORY "${MAHA_SOURCE}"
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE source_status OUTPUT_STRIP_TRAILING_WHITESPACE)
set(source_dirty false)
if(NOT source_status STREQUAL "")
    set(source_dirty true)
endif()
file(SHA256 "${GPU_TEST}" engine_build_id)
file(SHA256 "${ASSETCOOK}" assetcook_build_id)
file(SHA256 "${MAHA_SOURCE}/toolchain.lock.json" toolchain_lock_hash)
file(SHA256 "${cooked_asset}" cooked_sha256)
file(SHA256 "${bundle}/tick-0.bmp" bind_capture_sha256)
file(SHA256 "${bundle}/tick-30.bmp" halfway_capture_sha256)
file(SHA256 "${bundle}/tick-60.bmp" finished_capture_sha256)
file(SHA256 "${bundle}/retained-frame.bmp" retained_capture_sha256)
if(NOT finished_capture_sha256 STREQUAL retained_capture_sha256)
    message(FATAL_ERROR "Retained capture does not match the last verified frame")
endif()

file(WRITE "${bundle}/reports/gpu_skin_parity.json" "{
  \"schema_version\": 1,
  \"ticket\": \"MACH-67\",
  \"test\": \"T-M2-06\",
  \"status\": \"passed\",
  \"source_revision\": \"${source_revision}\",
  \"source_dirty\": ${source_dirty},
  \"engine_build_id\": \"${engine_build_id}\",
  \"assetcook_build_id\": \"${assetcook_build_id}\",
  \"toolchain_lock_hash\": \"${toolchain_lock_hash}\",
  \"build_configuration\": \"${BUILD_CONFIGURATION}\",
  \"target\": \"windows-x64\",
  \"runner\": \"CTest dx12_gpu_skin_parity / CMake ${CMAKE_VERSION}\",
  \"selected_module_graph\": ${selected},
  \"measurement\": ${gpu},
  \"artifact_sha256\": {
    \"pose.gltf\": \"${fixture_hash}\",
    \"pose.bin\": \"${fixture_buffer_hash}\",
    \"cpu-reference.json\": \"${reference_hash}\",
    \"cooked_asset\": \"${cooked_sha256}\",
    \"tick-0.bmp\": \"${bind_capture_sha256}\",
    \"tick-30.bmp\": \"${halfway_capture_sha256}\",
    \"tick-60.bmp\": \"${finished_capture_sha256}\",
    \"retained-frame.bmp\": \"${retained_capture_sha256}\"
  },
  \"artifacts\": {
    \"cooked_asset\": \"${cooked_path}\",
    \"cpu_reference\": \"cpu-reference.json\",
    \"measurements\": \"gpu.json\",
    \"captures\": [\"tick-0.bmp\", \"tick-30.bmp\", \"tick-60.bmp\", \"retained-frame.bmp\"]
  }
}
")
message(STATUS "GPU skin parity: max error ${max_error} m across ${frame_count} frames, ${adapter_errors} debug errors")
message(STATUS "GPU skin evidence: ${bundle}/reports/gpu_skin_parity.json")
