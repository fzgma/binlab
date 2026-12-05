cmake_minimum_required(VERSION 3.25)
project(BinLab VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest) # Provides the BUILD_TESTING option (default ON).
find_package(Threads REQUIRED)

function(binlab_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
    endif()
endfunction()

add_library(binlab_core STATIC
    src/core/version.cpp
    src/result/report.cpp
    src/input/file_source.cpp
    src/input/memory_source.cpp
    src/input/stdin_source.cpp
    src/input/reader.cpp
    src/decoder/decoder.cpp
    src/memory/system_memory.cpp
    src/memory/memory.cpp
    src/analyzer/analyzer.cpp
)
add_library(BinLab::Core ALIAS binlab_core)
target_compile_features(binlab_core PUBLIC cxx_std_23)
target_link_libraries(binlab_core PRIVATE Threads::Threads)
target_include_directories(binlab_core
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
binlab_warnings(binlab_core)

add_executable(binlab app/cli/main.cpp)
target_link_libraries(binlab PRIVATE BinLab::Core)
binlab_warnings(binlab)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
