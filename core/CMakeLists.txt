add_library(vortex64_core STATIC
    src/driver_interface.cpp
    src/cpu_detect.cpp
    src/smbios_acpi.cpp
    src/memory_spd.cpp
    src/gpu_display.cpp
    src/storage_smart.cpp
    src/devices_network.cpp
    src/settings.cpp
    src/software_audit.cpp
    src/security_battery.cpp
    src/report_engine.cpp
)

target_include_directories(vortex64_core
    PUBLIC
        "${CMAKE_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(vortex64_core
    PUBLIC
        advapi32
        kernel32
        user32
        setupapi
        cfgmgr32
        iphlpapi
        ws2_32
        dxgi
        psapi
        crypt32
        ole32
        oleaut32
        wbemuuid
        taskschd
        uuid
)
