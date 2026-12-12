cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED MAHA_CLI OR NOT EXISTS "${MAHA_CLI}" OR NOT DEFINED MAHA_SOURCE)
    message(FATAL_ERROR "Set MAHA_CLI and MAHA_SOURCE before running the character Player test.")
endif()

function(maha result_name)
    execute_process(
        COMMAND "${MAHA_CLI}" ${ARGN} --json
        OUTPUT_VARIABLE output
        ERROR_VARIABLE diagnostics
        RESULT_VARIABLE exit_code
        TIMEOUT 300)
    string(STRIP "${output}" output)
    string(JSON status ERROR_VARIABLE parse_error GET "${output}" status)
    if(NOT exit_code STREQUAL "0" OR NOT parse_error STREQUAL "NOTFOUND" OR NOT status STREQUAL "succeeded")
        message(FATAL_ERROR "maha ${ARGN} failed (${exit_code}).\n${output}\n${diagnostics}")
    endif()
    set("${result_name}" "${output}" PARENT_SCOPE)
endfunction()

string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef nonce)
set(scratch "${CMAKE_CURRENT_BINARY_DIR}/character-player-${nonce}")
set(project "${scratch}/character demo")
set(fixtures "${MAHA_SOURCE}/tests/fixtures/physics_arena")
file(MAKE_DIRECTORY "${scratch}")
maha(created project create "${project}" --preset "${fixtures}/character.preset.json")
file(COPY_FILE "${fixtures}/character.scene.json" "${project}/primitive.scene.json")
maha(resolved modules resolve --project "${project}")
maha(built build --project "${project}")
maha(run run --project "${project}" --headless --ticks 66)

string(JSON control_provider GET "${run}" result character_motor control_provider)
string(JSON simulation_tick GET "${run}" result character_motor tick)
string(JSON foot_x GET "${run}" result character_motor foot_position 0)
string(JSON owner_query GET "${run}" result character_motor hurtbox_owner_visible)
string(JSON dash_ticks GET "${run}" result character_motor dash_ticks)
string(JSON movement_provider GET "${resolved}" result bindings movement.player provider)
if(NOT control_provider STREQUAL "maha.control.top_down" OR NOT simulation_tick EQUAL 66
   OR NOT movement_provider STREQUAL "maha.move.character"
   OR NOT dash_ticks EQUAL 12 OR foot_x LESS 5.25 OR foot_x GREATER 5.62 OR NOT owner_query)
    message(FATAL_ERROR "The selected Player did not complete the fixed-tick dash and owner query.\n${run}")
endif()

string(JSON evidence SET "{}" build "${built}")
string(JSON evidence SET "${evidence}" modules "${resolved}")
string(JSON evidence SET "${evidence}" run "${run}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/character-player.evidence.json" "${evidence}\n")

file(REAL_PATH "${scratch}" resolved_scratch)
cmake_path(IS_PREFIX CMAKE_CURRENT_BINARY_DIR "${resolved_scratch}" NORMALIZE within_build)
if(within_build AND resolved_scratch STREQUAL scratch)
    file(REMOVE_RECURSE "${resolved_scratch}")
endif()
