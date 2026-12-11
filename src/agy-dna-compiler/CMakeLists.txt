cmake_minimum_required(VERSION 3.24)
project(agy_dna_compiler VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(agy_dna_compiler agy_dna_compiler.cpp)
target_compile_options(agy_dna_compiler PRIVATE /W4 /O2 /Oi /Ot /arch:AVX2 /utf-8 /EHsc /MT)
