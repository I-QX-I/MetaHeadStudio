cmake_minimum_required(VERSION 3.24)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" METAHEAD_PRODUCT_VERSION LIMIT_COUNT 1)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/MetaHeadStudio/FrameworkVersion.txt" METAHEAD_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/MetaHeadStudio/FrameworkVersion.txt")
project(MetaHeadStudio VERSION ${METAHEAD_VERSION} LANGUAGES CXX)
if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "This SKSE release targets Windows x64 with MSVC.")
endif()
if(CMAKE_GENERATOR MATCHES "^Ninja")
    # Ninja matches cl.exe's raw /showIncludes bytes. CMake may decode UTF-8 as the
    # system ANSI code page on localized Build Tools installations.
    set(probe_dir "${CMAKE_BINARY_DIR}/CMakeFiles/metahead-include-probe")
    file(MAKE_DIRECTORY "${probe_dir}")
    file(WRITE "${probe_dir}/metahead_include_probe.hpp" "// Dependency probe\n")
    file(WRITE "${probe_dir}/main.cpp" "#include \"metahead_include_probe.hpp\"\n")
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /Zs main.cpp
        WORKING_DIRECTORY "${probe_dir}" ENCODING NONE
        RESULT_VARIABLE probe_result OUTPUT_VARIABLE probe_out ERROR_VARIABLE probe_err)
    string(REPLACE "\\" "/" probe_output "${probe_out}\n${probe_err}")
    string(REGEX MATCH "[^\r\n]*metahead_include_probe[.]hpp" trace_line "${probe_output}")
    string(REGEX REPLACE "([A-Za-z]:/|//).*" "" include_prefix "${trace_line}")
    if(NOT probe_result EQUAL 0 OR NOT include_prefix OR include_prefix STREQUAL trace_line)
        message(FATAL_ERROR "Unable to detect the MSVC /showIncludes dependency prefix.")
    endif()
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${include_prefix}")
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" native_source_dir)
add_compile_options(/Brepro /experimental:deterministic "/pathmap:${native_source_dir}=MetaHeadStudio")
add_link_options(/Brepro /INCREMENTAL:NO)
add_subdirectory(src/agy-dna-compiler)
add_compile_definitions(MHS_PRODUCT_VERSION_STRING="${METAHEAD_PRODUCT_VERSION}")
add_subdirectory(src/metahead-framework)
target_compile_definitions(MetaHeadFramework PRIVATE
    MHS_VERSION_STRING="${PROJECT_VERSION}"
    MHS_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    MHS_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    MHS_VERSION_PATCH=${PROJECT_VERSION_PATCH})


