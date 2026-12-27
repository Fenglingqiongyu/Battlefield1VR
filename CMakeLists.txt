cmake_minimum_required(VERSION 3.20)

# Ensure static CRT (/MT in Release, /MTd in Debug) for all targets including FetchContent
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(Battfield1VR LANGUAGES C CXX)
enable_language(ASM_MASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# 1. MinHook v1.3.3 (static library; v1.3.3 tag has no CMakeLists.txt)
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.3
    GIT_SHALLOW TRUE
)
FetchContent_GetProperties(minhook)
if(NOT minhook_POPULATED)
    FetchContent_Populate(minhook)
endif()

if(NOT TARGET minhook)
    set(MINHOOK_HDE_SRC "${minhook_SOURCE_DIR}/src/hde/hde64.c")
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(MINHOOK_HDE_SRC "${minhook_SOURCE_DIR}/src/hde/hde32.c")
    endif()
    add_library(minhook STATIC
        "${minhook_SOURCE_DIR}/src/buffer.c"
        "${minhook_SOURCE_DIR}/src/hook.c"
        "${minhook_SOURCE_DIR}/src/trampoline.c"
        "${MINHOOK_HDE_SRC}"
    )
    target_include_directories(minhook PUBLIC
        "${minhook_SOURCE_DIR}/include"
    )
endif()

# 2. OpenXR-SDK v1.1.63 (static openxr_loader + headers)
set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_SDK_TESTS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    openxr
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG release-1.1.63
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(openxr)

if(TARGET openxr_loader)
    set_target_properties(openxr_loader PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endif()

# 使用纯 ASCII 相对路径调用 ml64 汇编 dxgi_thunks.asm，避免中文目录路径导致 MASM A1000 错误
set(DXGI_THUNKS_OBJ "${CMAKE_CURRENT_BINARY_DIR}/dxgi_thunks.obj")
file(RELATIVE_PATH DXGI_THUNKS_OBJ_REL "${CMAKE_CURRENT_SOURCE_DIR}" "${DXGI_THUNKS_OBJ}")
add_custom_command(
    OUTPUT "${DXGI_THUNKS_OBJ}"
    COMMAND "${CMAKE_ASM_MASM_COMPILER}" /c /nologo /Fo"${DXGI_THUNKS_OBJ_REL}" /Ta"src/proxy/dxgi_thunks.asm"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/proxy/dxgi_thunks.asm"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Assembling src/proxy/dxgi_thunks.asm (relative path)"
)

# 3. Main DXGI Proxy + OpenXR Bridge DLL
add_library(dxgi SHARED
    src/dllmain.cpp
    src/proxy/dxgi.def
    src/proxy/dxgi_proxy.h
    src/proxy/dxgi_proxy.cpp
    "${DXGI_THUNKS_OBJ}"
    src/core/config.h
    src/core/config.cpp
    src/core/logger.h
    src/core/logger.cpp
    src/hook/dx11_hook.h
    src/hook/dx11_hook.cpp
    src/hook/swap_chain_size.h
    src/hook/swap_chain_size.cpp
    src/hook/window_focus.h
    src/hook/window_focus.cpp
    src/input/infantry_controls.h
    src/input/infantry_controls.cpp
    src/ui/vr_panel.h
    src/ui/vr_panel.cpp
    src/ui/theater_overlay.h
    src/ui/theater_overlay.cpp
    src/vr/body_tracking_iface.h
    src/vr/openxr_bridge.h
    src/vr/openxr_bridge.cpp
    src/vr/xr_input.h
    src/vr/xr_input.cpp
    src/stereo/stereo_math.h
    src/stereo/stereo_math.cpp
    src/stereo/arm_ik.h
    src/stereo/arm_ik.cpp
    src/control/control_pipe.h
    src/control/control_pipe.cpp
    src/control/watchpoint.h
    src/control/watchpoint.cpp
    src/game/bf1_offsets.h
    src/game/bf1_camera.h
    src/game/bf1_camera.cpp
    src/game/bf1_camera_hook.h
    src/game/bf1_camera_hook.cpp
    src/game/bf1_weapon_vr.h
    src/game/bf1_weapon_vr.cpp
    src/game/bf1_skeleton_ik.h
    src/game/bf1_skeleton_ik.cpp
)

target_include_directories(dxgi PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(dxgi PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    XR_USE_GRAPHICS_API_D3D11
)

target_compile_options(dxgi PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:/W4>
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/std:c++17>
)

target_link_libraries(dxgi PRIVATE
    minhook
    OpenXR::openxr_loader
    OpenXR::headers
    d3d11.lib
    dxgi.lib
    user32.lib
    gdi32.lib
)

# Copy config/vr_bf1.ini next to dxgi.dll after build
add_custom_command(TARGET dxgi POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/config/vr_bf1.ini"
        "$<TARGET_FILE_DIR:dxgi>/vr_bf1.ini"
    COMMENT "Copying vr_bf1.ini next to dxgi.dll"
)

# 4. Standalone Smoke Test (NOT part of game deployment)
add_executable(bf1_vr_smoke_test WIN32
    tests/smoke_test.cpp
)

target_compile_definitions(bf1_vr_smoke_test PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

target_compile_options(bf1_vr_smoke_test PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:/W4>
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/std:c++17>
)

target_link_libraries(bf1_vr_smoke_test PRIVATE
    d3d11.lib
    dxgi.lib
    user32.lib
    shell32.lib
)

# 5. Stereo Math Unit Test
add_executable(bf1_vr_math_test
    tests/stereo_math_test.cpp
    src/stereo/stereo_math.h
    src/stereo/stereo_math.cpp
    src/stereo/arm_ik.h
    src/stereo/arm_ik.cpp
)

target_include_directories(bf1_vr_math_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_options(bf1_vr_math_test PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:/W4>
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/std:c++17>
)

# 6. Infantry Controls Unit Test
add_executable(bf1_vr_input_test
    tests/infantry_controls_test.cpp
    src/input/infantry_controls.h
    src/input/infantry_controls.cpp
    src/core/config.h
    src/core/config.cpp
    src/core/logger.h
    src/core/logger.cpp
    src/proxy/dxgi_proxy.h
    src/proxy/dxgi_proxy.cpp
    src/game/bf1_camera.h
    src/game/bf1_camera.cpp
    src/game/bf1_weapon_vr.h
    src/game/bf1_weapon_vr.cpp
    src/stereo/stereo_math.h
    src/stereo/stereo_math.cpp
)

target_include_directories(bf1_vr_input_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(bf1_vr_input_test PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

target_compile_options(bf1_vr_input_test PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:/W4>
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/std:c++17>
)

target_link_libraries(bf1_vr_input_test PRIVATE
    minhook
    user32.lib
)

# 7. VR Settings Panel Unit Test
add_executable(bf1_vr_panel_test
    tests/vr_panel_test.cpp
    src/ui/vr_panel.h
    src/ui/vr_panel.cpp
    src/ui/theater_overlay.h
    src/ui/theater_overlay.cpp
)

target_include_directories(bf1_vr_panel_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(bf1_vr_panel_test PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

target_compile_options(bf1_vr_panel_test PRIVATE
    $<$<COMPILE_LANGUAGE:C,CXX>:/W4>
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/std:c++17>
)

target_link_libraries(bf1_vr_panel_test PRIVATE
    user32.lib
    gdi32.lib
)
