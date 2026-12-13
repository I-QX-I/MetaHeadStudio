cmake_minimum_required(VERSION 3.24)
project(MetaHeadPublicChecks LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use MSVC on Windows x64")
endif()

# This target deliberately has no dependency on the game or on MHS_SDK.
add_subdirectory(../../src/agy-dna-compiler dna)
add_executable(sdk_client_acceptance ../extension_client.c ../extension_client_cpp.cpp)
target_compile_features(sdk_client_acceptance PRIVATE c_std_11 cxx_std_20)
target_compile_options(sdk_client_acceptance PRIVATE /utf-8 /W4)
