cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/dx12_test.cmake")

foreach(required IN ITEMS GPU_TEST ASSETCOOK MAHA_CLI MAHA_SOURCE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(evidence "${CMAKE_CURRENT_BINARY_DIR}/toon-evidence/${nonce}")
set(project "${evidence}/toon project")
file(MAKE_DIRECTORY "${evidence}/reports")

function(run_checked name tool)
    execute_process(COMMAND "${tool}" ${ARGN} OUTPUT_VARIABLE response ERROR_VARIABLE diagnostics
        RESULT_VARIABLE code TIMEOUT 320)
    file(WRITE "${evidence}/${name}.json" "${response}")
    file(WRITE "${evidence}/${name}.log" "${diagnostics}")
    if(NOT code STREQUAL "0")
        message(FATAL_ERROR "${name} failed (${code}).\n${response}\n${diagnostics}")
    endif()
    set("${name}" "${response}" PARENT_SCOPE)
endfunction()

run_checked(gpu "${GPU_TEST}" --toon "${evidence}/reports")
file(READ "${evidence}/reports/toon-gpu.json" native)
file(READ "${MAHA_SOURCE}/presets/foundation.primitive.preset.json" preset)
foreach(module IN ITEMS maha.render.toon maha.animation)
    string(JSON slot LENGTH "${preset}" modules)
    string(JSON preset SET "${preset}" modules "${slot}" "{\"id\":\"${module}\",\"version\":\"0.1.0\"}")
endforeach()
string(JSON preset SET "${preset}" bindings render.style "\"maha.render.toon\"")
file(WRITE "${evidence}/toon.preset.json" "${preset}\n")
run_checked(created "${MAHA_CLI}" project create "${project}" --preset "${evidence}/toon.preset.json" --json)
file(COPY "${MAHA_SOURCE}/tests/fixtures/assets/" DESTINATION "${project}")
set(variant_source "${MAHA_SOURCE}/tests/fixtures/toon_chart/variants.json")
file(READ "${variant_source}" variants)
file(COPY_FILE "${variant_source}" "${project}/toon-variants.json")
run_checked(ready "${ASSETCOOK}" cook --project "${project}" --source triangle.gltf --style toon --variants toon-variants.json)
string(JSON id GET "${ready}" result asset_id)
string(JSON record GET "${ready}" result record)
file(SHA256 "${record}" retained_record)
set(rejected_bands "[]")
foreach(bands IN ITEMS "[0.75,0.25]" "[0.5,0.5000000001]" "[1e-60,0.5]" "[0.5,0.999999999999]")
    string(JSON invalid_variants SET "${variants}" materials 0 toon bands "${bands}")
    file(WRITE "${project}/invalid-variants.json" "${invalid_variants}\n")
    execute_process(COMMAND "${ASSETCOOK}" cook --project "${project}" --source triangle.gltf
        --style toon --variants invalid-variants.json OUTPUT_VARIABLE rejected RESULT_VARIABLE rejected_exit TIMEOUT 30)
    string(JSON rejected_code GET "${rejected}" code)
    file(SHA256 "${record}" checked_record)
    if(NOT rejected_exit STREQUAL "1" OR NOT rejected_code STREQUAL "E_ASSET_STYLE" OR NOT checked_record STREQUAL retained_record)
        message(FATAL_ERROR "Invalid Toon bands changed the existing ready cache.\n${rejected}")
    endif()
    string(JSON rejected_index LENGTH "${rejected_bands}")
    string(JSON rejected_bands SET "${rejected_bands}" "${rejected_index}" "${rejected}")
endforeach()

file(READ "${project}/triangle.gltf" source)
string(JSON blend_src SET "${source}" materials 0 alphaMode "\"BLEND\"")
file(WRITE "${project}/blend.gltf" "${blend_src}\n")
execute_process(COMMAND "${ASSETCOOK}" cook --project "${project}" --source blend.gltf
    --style toon --variants toon-variants.json OUTPUT_VARIABLE blend RESULT_VARIABLE blend_exit TIMEOUT 30)
string(JSON blend_code GET "${blend}" code)
if(NOT blend_exit STREQUAL "1" OR NOT blend_code STREQUAL "E_ASSET_MATERIAL")
    message(FATAL_ERROR "A transparent particle material entered the Toon outline path.\n${blend}")
endif()

file(WRITE "${project}/primitive.scene.json" "{
  \"schema_version\": 1,
  \"camera\": {\"eye\": [-5, -8, 5], \"direction\": [1, 1, -0.24], \"up\": [0, 0, 1],
                \"fov_degrees\": 60, \"near\": 0.1, \"far\": 200},
  \"entities\": [{
    \"id\": \"70000000-0000-4000-8000-000000000001\", \"parent\": null,
    \"components\": {
      \"transform\": {\"translation\": [0, 0, 0], \"rotation\": [0, 0, 0, 1], \"scale\": [1, 1, 1]},
      \"mesh_renderer\": {\"asset_id\": \"${id}\", \"color\": [1, 1, 1, 1]}
    }
  }]
}\n")
run_checked(resolved "${MAHA_CLI}" modules resolve --project "${project}" --json)
run_checked(built "${MAHA_CLI}" build --project "${project}" --json)
run_checked(rendered "${MAHA_CLI}" run --project "${project}" --headless --ticks 2 --gpu-debug ${test_dx12_args}
    --capture "${evidence}/reports/toon-player.bmp" --json)
string(JSON provider GET "${rendered}" result render_style provider)
string(JSON errors GET "${rendered}" result gpu errors)
string(JSON frames GET "${rendered}" result gpu shared_scene frames)
if(NOT provider STREQUAL "maha.render.toon" OR NOT errors EQUAL 0 OR NOT frames EQUAL 2)
    message(FATAL_ERROR "The selected Toon Player did not render verified frames.\n${rendered}")
endif()

set(receipt "${project}/.maha/build.json")
file(SHA256 "${receipt}" original_receipt)
file(READ "${record}" toon_record)
run_checked(without_toon "${ASSETCOOK}" cook --project "${project}" --source triangle.gltf --style pbr)
string(JSON updated_id GET "${without_toon}" result asset_id)
execute_process(COMMAND "${MAHA_CLI}" build --project "${project}" --json
    OUTPUT_VARIABLE missing_variant RESULT_VARIABLE missing_variant_exit TIMEOUT 30)
string(JSON variant_code GET "${missing_variant}" diagnostics 0 code)
file(SHA256 "${receipt}" checked_receipt)
file(WRITE "${record}" "${toon_record}")
if(NOT updated_id STREQUAL id OR NOT missing_variant_exit STREQUAL "1"
    OR NOT variant_code STREQUAL "E_RENDER_TOON_MATERIAL" OR NOT checked_receipt STREQUAL original_receipt)
    message(FATAL_ERROR "A missing Toon variant replaced the last valid build.\n${missing_variant}")
endif()

string(JSON report SET "{}" native "${native}")
string(JSON report SET "${report}" build "${built}")
string(JSON report SET "${report}" player "${rendered}")
string(JSON report SET "${report}" invalid_bands "${rejected_bands}")
string(JSON report SET "${report}" transparent_outline "${blend}")
string(JSON report SET "${report}" missing_variant "${missing_variant}")
string(JSON report SET "${report}" retained_build_receipt_sha256 "\"${original_receipt}\"")
file(SHA256 "${variant_source}" variant_hash)
string(JSON report SET "${report}" fixture_sha256 "\"${variant_hash}\"")
file(WRITE "${evidence}/reports/toon_reference.json" "${report}\n")
message(STATUS "Toon GPU and Player evidence: ${evidence}/reports/toon_reference.json")
