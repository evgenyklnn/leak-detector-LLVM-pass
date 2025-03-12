# This CMakeLists file is for clangd hinting. To build and run use Makefile
cmake_minimum_required(VERSION 3.13)
project(LeakDetector)

find_package(LLVM REQUIRED CONFIG)
add_definitions(${LLVM_DEFINITIONS})
include_directories(${LLVM_INCLUDE_DIRS})

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(LeakDetector MODULE
    LeakDetector.cpp
)

target_link_libraries(LeakDetector PRIVATE
    LLVMCore
)