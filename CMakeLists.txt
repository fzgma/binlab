cmake_minimum_required(VERSION 3.25)

# Guard before project(), which initializes the toolchain.
if(CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg" AND
   (NOT DEFINED VCPKG_MANIFEST_INSTALL OR VCPKG_MANIFEST_INSTALL))
    message(FATAL_ERROR "Set VCPKG_MANIFEST_INSTALL=OFF before configuring. Prepare vcpkg packages separately.")
endif()
project(BinLab VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest) # Provides the BUILD_TESTING option (default ON).
find_package(Threads REQUIRED)
include(cmake/Dependencies.cmake)
include(GNUInstallDirs)

function(binlab_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
    endif()
endfunction()

add_library(binlab_core STATIC
    src/core/version.cpp
    src/core/core.cpp
    src/config/configuration.cpp
    src/result/report.cpp
    src/input/file_source.cpp
    src/input/memory_source.cpp
    src/input/stdin_source.cpp
    src/input/reader.cpp
    src/decoder/decoder.cpp
    src/memory/system_memory.cpp
    src/memory/memory.cpp
    src/analyzer/analyzer.cpp
    src/analyzer/statistics.cpp
    src/analyzer/structured.cpp
    src/analyzer/compression.cpp
    src/execution/worker_pool.cpp
    src/execution/coordinator.cpp
    src/task/task.cpp
    src/result/result_sink.cpp
    src/result/exporter.cpp
    src/result/text_report.cpp
)
add_library(BinLab::Core ALIAS binlab_core)
set_target_properties(binlab_core PROPERTIES EXPORT_NAME Core)
target_compile_features(binlab_core PUBLIC cxx_std_23)
target_link_libraries(binlab_core PRIVATE Threads::Threads
    BinLab::DepTomlPlusPlus BinLab::DepBoostJSON BinLab::DepBoostMath
    BinLab::DepZLIB BinLab::DepZstd BinLab::DepXXHash)
target_include_directories(binlab_core
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
           "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
binlab_warnings(binlab_core)

add_executable(binlab app/cli/main.cpp)
target_link_libraries(binlab PRIVATE BinLab::Core BinLab::DepCLI11)
binlab_warnings(binlab)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS binlab_core binlab_dep_TomlPlusPlus binlab_dep_BoostJSON binlab_dep_BoostMath
    binlab_dep_ZLIB binlab_dep_Zstd binlab_dep_XXHash EXPORT BinLabTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(TARGETS binlab RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/binlab DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT BinLabTargets NAMESPACE BinLab:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/BinLab)
configure_package_config_file(cmake/BinLabConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/BinLabConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/BinLab)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/BinLabConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/BinLabConfig.cmake" "${CMAKE_CURRENT_BINARY_DIR}/BinLabConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/BinLab)
option(BINLAB_BUILD_EXAMPLES "Build public Core API example" OFF)
if(BINLAB_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
