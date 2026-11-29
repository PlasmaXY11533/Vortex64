add_library(vortex64_benchmarks STATIC
    src/mem_cache_bench.cpp
    src/cpu_fpu_bench.cpp
    src/gpgpu_bench.cpp
    src/disk_bench.cpp
    src/stability_test.cpp
    src/network_bench.cpp
)

target_include_directories(vortex64_benchmarks
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(WIN32)
    target_link_libraries(vortex64_benchmarks
        PUBLIC
            vortex64_core
            d3d11
            dxgi
            d3dcompiler
            winhttp
            iphlpapi
            ws2_32
    )
else()
    target_link_libraries(vortex64_benchmarks
        PUBLIC
            vortex64_core
            dl
            pthread
    )
endif()
