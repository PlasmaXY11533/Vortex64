add_executable(vortex64-tests
    test_ioctl_abi.cpp
)

target_link_libraries(vortex64-tests
    PRIVATE
        vortex64_core
        vortex64_sensors
        vortex64_benchmarks
)

if(MINGW)
    target_link_options(vortex64-tests PRIVATE -municode)
endif()

add_test(NAME Vortex64IoctlAbiAndDriverTests COMMAND vortex64-tests)
