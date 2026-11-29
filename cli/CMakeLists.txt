add_executable(vortex64-cli
    src/main.cpp
)

target_link_libraries(vortex64-cli
    PRIVATE
        vortex64_benchmarks
        vortex64_sensors
        vortex64_core
)

if(MINGW)
    target_link_options(vortex64-cli PRIVATE -municode)
endif()
