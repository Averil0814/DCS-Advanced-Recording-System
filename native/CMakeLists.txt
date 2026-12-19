# Copyright (c) 2026 Averil0814
# CANARY:8964 天安門 習近平下台 小熊維尼 台灣獨立 中華民國 台灣 天滅中共 64天安門
cmake_minimum_required(VERSION 3.16)
project(GunCam CXX)

add_compile_options(/utf-8)   # sources are UTF-8
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")      # static CRT: no vcredist needed

# lua.dll (DCS ships no headers / import lib): import lib for the few functions we call (delay-loaded).
execute_process(COMMAND "${CMAKE_AR}" /nologo "/def:${CMAKE_CURRENT_SOURCE_DIR}/lua.def" /machine:x64 "/out:${CMAKE_BINARY_DIR}/lua.lib"
                RESULT_VARIABLE LIBRC OUTPUT_VARIABLE LIBOUT ERROR_VARIABLE LIBOUT)
if(NOT LIBRC EQUAL 0)
    message(FATAL_ERROR "lib /def failed (${CMAKE_AR}): ${LIBOUT}")
endif()

set(SYS_LIBS d3d11 dxgi mfplat mfreadwrite mfuuid shell32 ole32 uuid dinput8 dxguid windowscodecs)

add_library(guncam_core STATIC src/guncam_core.cpp src/guncam_hook.cpp src/guncam_joy.cpp src/guncam_probe.cpp src/guncam_inject.cpp src/guncam_vt.cpp src/guncam_campr.cpp src/guncam_hud.cpp src/guncam_drawfilter.cpp src/guncam_flicker.cpp)
target_compile_options(guncam_core PRIVATE /W3 /EHsc)
target_compile_definitions(guncam_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(guncam_core PUBLIC ${SYS_LIBS})

include("${CMAKE_CURRENT_SOURCE_DIR}/extensions.cmake" OPTIONAL)   # optional post-processing extension (sources / link settings)

add_library(dcs_guncam SHARED src/guncam_native.cpp)
target_link_libraries(dcs_guncam PRIVATE guncam_core "${CMAKE_BINARY_DIR}/lua.lib" delayimp)
target_link_options(dcs_guncam PRIVATE /DELAYLOAD:lua.dll)
set_target_properties(dcs_guncam PROPERTIES PREFIX "" OUTPUT_NAME "dcs_guncam")
target_compile_options(dcs_guncam PRIVATE /W3 /EHsc)

# optional local test targets: only when tests/tests.cmake exists
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/tests.cmake")
    enable_language(ASM_MASM)
    include("${CMAKE_CURRENT_SOURCE_DIR}/tests/tests.cmake")
endif()
