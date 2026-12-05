add_executable(binlab_foundation_tests foundation_tests.cpp)
target_link_libraries(binlab_foundation_tests PRIVATE BinLab::Core)
binlab_warnings(binlab_foundation_tests)

foreach(part IN ITEMS input memory analyzer result_pipeline configuration)
    add_executable(binlab_${part}_tests ${part}_tests.cpp)
    target_link_libraries(binlab_${part}_tests PRIVATE BinLab::Core Threads::Threads)
    target_include_directories(binlab_${part}_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
    binlab_warnings(binlab_${part}_tests)
endforeach()
target_link_libraries(binlab_result_pipeline_tests PRIVATE BinLab::DepBoostJSON)
add_executable(binlab_cli_cancel_tests cli_cancel_tests.cpp)
target_link_libraries(binlab_cli_cancel_tests PRIVATE Threads::Threads)
target_compile_features(binlab_cli_cancel_tests PRIVATE cxx_std_23)
binlab_warnings(binlab_cli_cancel_tests)
add_executable(binlab_stdin_probe stdin_probe.cpp)
target_link_libraries(binlab_stdin_probe PRIVATE BinLab::Core Threads::Threads)
binlab_warnings(binlab_stdin_probe)

add_executable(binlab_dependency_tests dependency_tests.cpp)
target_link_libraries(binlab_dependency_tests PRIVATE BinLab::Core Catch2::Catch2WithMain BinLab::DepCLI11
    BinLab::DepTomlPlusPlus BinLab::DepBoostJSON BinLab::DepBoostMath BinLab::DepZLIB BinLab::DepZstd BinLab::DepXXHash)
binlab_warnings(binlab_dependency_tests)

set(BINLAB_TEST_SCRIPT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
include("${CMAKE_CURRENT_SOURCE_DIR}/RegisterTests.cmake")
binlab_register_tests()

# Relocatable CI packages use these exact executables and the shared registry.
file(GENERATE OUTPUT "${PROJECT_BINARY_DIR}/ci-programs-$<CONFIG>.txt" CONTENT
    "$<TARGET_FILE:binlab>\n$<TARGET_FILE:binlab_foundation_tests>\n$<TARGET_FILE:binlab_input_tests>\n$<TARGET_FILE:binlab_memory_tests>\n$<TARGET_FILE:binlab_analyzer_tests>\n$<TARGET_FILE:binlab_result_pipeline_tests>\n$<TARGET_FILE:binlab_configuration_tests>\n$<TARGET_FILE:binlab_cli_cancel_tests>\n$<TARGET_FILE:binlab_stdin_probe>\n$<TARGET_FILE:binlab_dependency_tests>\n")

# A separate translation unit per public header prevents transitive include
# order from hiding missing includes. Built by default alongside runtime tests.
file(GLOB_RECURSE public_headers CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/include/binlab/*.hpp")
set(header_sources)
foreach(header IN LISTS public_headers)
    file(RELATIVE_PATH relative_header "${PROJECT_SOURCE_DIR}/include" "${header}")
    string(MAKE_C_IDENTIFIER "${relative_header}" header_id)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${header_id}.cpp")
    file(WRITE "${source}" "#include <${relative_header}>\n")
    list(APPEND header_sources "${source}")
endforeach()
add_library(binlab_header_checks OBJECT ${header_sources})
target_link_libraries(binlab_header_checks PRIVATE BinLab::Core)
binlab_warnings(binlab_header_checks)

# Internal memory/analyzer interfaces also need self-contained includes.
file(GLOB_RECURSE internal_headers CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/src/*.hpp")
set(internal_header_sources)
foreach(header IN LISTS internal_headers)
    file(RELATIVE_PATH relative_header "${PROJECT_SOURCE_DIR}/src" "${header}")
    string(MAKE_C_IDENTIFIER "${relative_header}" header_id)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/internal_headers/${header_id}.cpp")
    file(WRITE "${source}" "#include <${relative_header}>\n")
    list(APPEND internal_header_sources "${source}")
endforeach()
add_library(binlab_internal_header_checks OBJECT ${internal_header_sources})
target_include_directories(binlab_internal_header_checks PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(binlab_internal_header_checks PRIVATE BinLab::Core BinLab::DepBoostJSON)
binlab_warnings(binlab_internal_header_checks)
