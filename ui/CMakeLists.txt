set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/imgui")

add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
)

target_include_directories(imgui
    PUBLIC
        "${IMGUI_DIR}"
        "${IMGUI_DIR}/backends"
)

target_link_libraries(imgui
    PUBLIC
        d3d11
        dxgi
        dwmapi
        d3dcompiler
)

add_executable(vortex64 WIN32
    src/main.cpp
    src/app.cpp
    src/monitor_diag.cpp
    src/resources.rc
)

target_link_libraries(vortex64
    PRIVATE
        vortex64_core
        vortex64_sensors
        vortex64_benchmarks
        imgui
        d3d11
        dxgi
        comdlg32
)

if(MINGW)
    target_link_options(vortex64 PRIVATE -municode -mwindows)
endif()
