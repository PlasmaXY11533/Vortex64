cmake_minimum_required(VERSION 3.24)

project(Vortex64
    VERSION 1.0.0
    DESCRIPTION "Vortex64 Hardware Diagnostics, Sensors & Benchmarking Suite"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "Vortex64 targets Windows 10/11 x64 exclusively.")
endif()

option(VORTEX64_BUILD_TESTS "Build Ring-3 unit & ABI verification tests" ON)
option(VORTEX64_BUILD_DRIVER_MSBUILD "Attempt to build hwaccess.sys via MSBuild/WDK if available" OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if(MSVC)
    add_compile_options(/W4 /WX /permissive- /utf-8)
else()
    add_compile_options(-Wall -Wextra -Werror -Wpedantic)
endif()

add_subdirectory(core)
add_subdirectory(sensors)
add_subdirectory(benchmarks)
add_subdirectory(cli)
add_subdirectory(ui)

if(VORTEX64_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(VORTEX64_BUILD_DRIVER_MSBUILD)
    find_program(MSBUILD_EXE msbuild)
    if(MSBUILD_EXE)
        add_custom_target(hwaccess_driver ALL
            COMMAND "${MSBUILD_EXE}"
                "${CMAKE_SOURCE_DIR}/driver/hwaccess.vcxproj"
                /p:Configuration=$<IF:$<CONFIG:Debug>,Debug,Release>
                /p:Platform=x64
                /p:OutDir=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/driver"
            COMMENT "Building Ring-0 driver hwaccess.sys via MSBuild/WDK"
        )
    else()
        message(WARNING "MSBuild not found; build driver/hwaccess.vcxproj from WDK Developer Command Prompt or use Makefile.")
    endif()
endif()
