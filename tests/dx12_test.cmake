# Only add this flag to rendering calls. A simulation without a capture must stay headless.
set(test_dx12_args "")
set(test_software_adapter OFF)
if("$ENV{MAHA_TEST_WARP}" STREQUAL "1")
    set(test_dx12_args --software-dx12)
    set(test_software_adapter ON)
endif()
