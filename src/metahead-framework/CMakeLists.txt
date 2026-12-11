cmake_minimum_required(VERSION 3.24)
project(MetaHeadFramework LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(VENDOR_SDK "$ENV{MHS_SDK}" CACHE PATH "Directory containing the prepared C++ SDK")
if(NOT VENDOR_SDK)
    set(VENDOR_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/vendor/cpp-sdk")
endif()
set(IMGUI_DIR  "${VENDOR_SDK}/imgui")

add_compile_options(/utf-8 /W3 /EHsc /MP /O2 /Zc:__cplusplus /Zc:preprocessor /permissive-)
add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
    SPDLOG_COMPILED_LIB
    FMT_SHARED=0
    ENABLE_SKYRIM_SE=1
    ENABLE_SKYRIM_AE=1
    ENABLE_SKYRIM_VR=1
)

set(IMGUI_SOURCES
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
)

# Helper for CommonLibSSE-NG Multi-Runtime (SE 1.5.97 + AE 1.6.x) DLLs
function(configure_skse_plugin target_name)
    target_include_directories(${target_name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/vendor"
        "${VENDOR_SDK}"
        "${IMGUI_DIR}"
        "${VENDOR_SDK}/commonlibsse-ng/include"
        "${VENDOR_SDK}/commonlibsse-ng/extern/openvr/headers"
        "${VENDOR_SDK}/vcpkg/include"
        "${VENDOR_SDK}/vcpkg/include/directxtk"
    )
    target_link_libraries(${target_name} PRIVATE
        "${VENDOR_SDK}/commonlibsse-ng/lib/CommonLibSSE.lib"
        "${VENDOR_SDK}/vcpkg/lib/spdlog.lib"
        "${VENDOR_SDK}/vcpkg/lib/fmt.lib"
        d3d11
        dxgi
        d3dcompiler
        version
        dbghelp
        bcrypt
        advapi32
        user32
        gdi32
        shell32
        ole32
        windowscodecs
    )
endfunction()

# Build-time deterministic DXBC compute shader cache (`0 ms` runtime FXC compile!)
add_executable(agy_m2_shader_compiler EXCLUDE_FROM_ALL ../agy-m2-gpu-composer/compile_hlsl_tool.cpp)
target_link_libraries(agy_m2_shader_compiler PRIVATE d3dcompiler)
set(AGY_M2_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(AGY_M2_PRECOMPILED_HEADER "${AGY_M2_GEN_DIR}/agy_m2_precompiled_shaders.h")
add_custom_command(
    OUTPUT "${AGY_M2_PRECOMPILED_HEADER}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${AGY_M2_GEN_DIR}"
    COMMAND $<TARGET_FILE:agy_m2_shader_compiler> "${AGY_M2_PRECOMPILED_HEADER}"
    DEPENDS agy_m2_shader_compiler "${CMAKE_CURRENT_SOURCE_DIR}/../agy-m2-gpu-composer/hlsl_kernels.h"
    COMMENT "Precompiling AGY M2 HLSL compute shaders to deterministic DXBC"
    VERBATIM
)
add_custom_target(agy_m2_precompiled_shaders DEPENDS "${AGY_M2_PRECOMPILED_HEADER}")

# 2. Primary Unified Runtime + MetaHead Studio Plugin: MetaHeadFramework.dll
add_library(metahead_imgui OBJECT ${IMGUI_SOURCES})
target_include_directories(metahead_imgui PRIVATE "${IMGUI_DIR}")
target_compile_options(metahead_imgui PRIVATE /cgthreads1)
add_library(MetaHeadFramework SHARED
    plugin_main.cpp
    papyrus_bridge.cpp
    $<TARGET_OBJECTS:metahead_imgui>
)
configure_skse_plugin(MetaHeadFramework)
target_link_libraries(MetaHeadFramework PRIVATE dxguid)
add_dependencies(MetaHeadFramework agy_m2_precompiled_shaders)
target_include_directories(MetaHeadFramework PRIVATE "${AGY_M2_GEN_DIR}")
target_compile_options(MetaHeadFramework PRIVATE /cgthreads1 /bigobj)
if(CMAKE_GENERATOR MATCHES "^Ninja" AND CMAKE_BUILD_TYPE STREQUAL "Release")
    set(framework_compiler "${CMAKE_CURRENT_SOURCE_DIR}/compile_framework.cmake")
    set_property(TARGET MetaHeadFramework PROPERTY CXX_COMPILER_LAUNCHER
        "${CMAKE_COMMAND};-P;${framework_compiler};--")
    set_property(SOURCE plugin_main.cpp papyrus_bridge.cpp APPEND PROPERTY OBJECT_DEPENDS "${framework_compiler}")
endif()

add_executable(runtime_acceptance ../../tests/runtime_acceptance.cpp ../../tests/studio_clicks.cpp $<TARGET_OBJECTS:metahead_imgui>)
add_dependencies(runtime_acceptance agy_m2_precompiled_shaders)
add_executable(studio_pointer_replay EXCLUDE_FROM_ALL ../../tests/studio_pointer_replay.cpp $<TARGET_OBJECTS:metahead_imgui>)
add_dependencies(studio_pointer_replay agy_m2_precompiled_shaders)
add_executable(groom_index_cache EXCLUDE_FROM_ALL ../../tests/groom_index_cache.cpp)
add_dependencies(groom_index_cache agy_m2_precompiled_shaders)
target_include_directories(groom_index_cache PRIVATE "${AGY_M2_GEN_DIR}")
target_link_libraries(groom_index_cache PRIVATE d3d11 d3dcompiler)
target_include_directories(studio_pointer_replay PRIVATE "${IMGUI_DIR}" "${AGY_M2_GEN_DIR}")
target_link_libraries(studio_pointer_replay PRIVATE d3d11 dxgi d3dcompiler imm32)
add_executable(actor_face_probe EXCLUDE_FROM_ALL ../../tests/actor_face_probe.cpp)
target_include_directories(actor_face_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${VENDOR_SDK}/vcpkg/include")
add_executable(whole_hair_probe EXCLUDE_FROM_ALL ../../tests/whole_hair_probe.cpp)
add_dependencies(whole_hair_probe agy_m2_precompiled_shaders)
target_include_directories(whole_hair_probe PRIVATE "${VENDOR_SDK}/vcpkg/include" "${AGY_M2_GEN_DIR}")
target_link_libraries(whole_hair_probe PRIVATE d3d11 dxgi d3dcompiler windowscodecs ole32)
add_executable(external_hair_stream_test EXCLUDE_FROM_ALL ../../tests/external_hair_stream_test.cpp)
add_dependencies(external_hair_stream_test agy_m2_precompiled_shaders)
target_include_directories(external_hair_stream_test PRIVATE "${VENDOR_SDK}/vcpkg/include" "${AGY_M2_GEN_DIR}")
target_link_libraries(external_hair_stream_test PRIVATE d3d11 dxgi d3dcompiler windowscodecs ole32)
target_include_directories(runtime_acceptance PRIVATE "${IMGUI_DIR}" "${VENDOR_SDK}/vcpkg/include" "${AGY_M2_GEN_DIR}")
target_link_libraries(runtime_acceptance PRIVATE d3d11 dxgi d3dcompiler psapi ole32 windowscodecs
    "${VENDOR_SDK}/vcpkg/lib/spdlog.lib" "${VENDOR_SDK}/vcpkg/lib/fmt.lib")


# Optional author SDK example, deliberately separate from player installations.
add_library(MetaHeadStudioInspector SHARED EXCLUDE_FROM_ALL ../../examples/sdk/studio_inspector.cpp)
configure_skse_plugin(MetaHeadStudioInspector)

# Exercise the same linked CommonLib readers as the installed plugin, without a game process.
add_executable(runtime_db_probe EXCLUDE_FROM_ALL ../../tests/runtime_db_probe.cpp)
configure_skse_plugin(runtime_db_probe)
target_compile_definitions(runtime_db_probe PRIVATE ENABLE_COMMONLIBSSE_TESTING)
if(framework_compiler)
    # The address-library probe is distributed as reproducibility evidence alongside the DLL.
    target_compile_options(runtime_db_probe PRIVATE /cgthreads1)
    set_property(TARGET runtime_db_probe PROPERTY CXX_COMPILER_LAUNCHER
        "${CMAKE_COMMAND};-P;${framework_compiler};--")
    set_property(SOURCE ../../tests/runtime_db_probe.cpp APPEND PROPERTY OBJECT_DEPENDS "${framework_compiler}")
endif()

enable_language(C)
add_executable(sdk_client_acceptance EXCLUDE_FROM_ALL ../../tests/extension_client.c ../../tests/extension_client_cpp.cpp)
add_executable(papyrus_result_replay EXCLUDE_FROM_ALL ../../tests/papyrus_result_replay.cpp)
set_target_properties(sdk_client_acceptance PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

