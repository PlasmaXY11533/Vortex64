add_library(vortex64_sensors STATIC
    src/superio_probe.cpp
    src/cpu_gpu_drive_sensors.cpp
    src/sensor_outputs.cpp
    src/tray_osd.cpp
    src/sensor_manager.cpp
)

target_include_directories(vortex64_sensors
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(WIN32)
    target_link_libraries(vortex64_sensors
        PUBLIC
            vortex64_core
            ws2_32
            winmm
            shell32
            gdi32
    )
else()
    target_link_libraries(vortex64_sensors
        PUBLIC
            vortex64_core
            rt
            pthread
    )
endif()
