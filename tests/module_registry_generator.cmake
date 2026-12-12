cmake_minimum_required(VERSION 3.25)

set(generator "${CMAKE_CURRENT_LIST_DIR}/../tools/module_registry/generate.cmake")
set(fixture "${CMAKE_CURRENT_BINARY_DIR}/module_registry_generator_test")
file(MAKE_DIRECTORY "${fixture}")

function(run_generator lock name expected)
    file(WRITE "${fixture}/${name}.json" "${lock}")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DLOCK_FILE=${fixture}/${name}.json"
        "-DOUTPUT_FILE=${fixture}/registered.cpp" -P "${generator}"
        RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(NOT result EQUAL expected)
        message(FATAL_ERROR "${name} had exit status ${result}, expected ${expected}. ${diagnostic}")
    endif()
endfunction()

run_generator([=[{
    "modules": [{"id":"test.asset","kind":"content"}, {"id":"test.some_name","kind":"native"},
                {"id":"test.script","kind":"luau"}, {"id":"test.other","kind":"native"}],
    "activation_order": ["test.other","test.script","test.some_name","test.asset"]
}]=] mixed 0)
file(READ "${fixture}/registered.cpp" generated)
string(FIND "${generated}" "RegisterModule_test_dother()," first)
string(FIND "${generated}" "RegisterModule_test_dsome_uname()," second)
if(first LESS 0 OR second LESS_EQUAL first OR generated MATCHES "RegisterModule_test_d(asset|script)")
    message(FATAL_ERROR "Native registration table did not retain the resolved order and native subset")
endif()

run_generator([=[{
    "modules": [{"id":"test.first","kind":"native"}, {"id":"test.second","kind":"native"}],
    "activation_order": ["test.first","test.first"]
}]=] duplicate 1)
file(READ "${fixture}/registered.cpp" preserved)
if(NOT preserved STREQUAL generated)
    message(FATAL_ERROR "Failed lock generation replaced the previous registration table")
endif()
