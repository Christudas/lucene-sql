cmake_minimum_required(VERSION 3.16)
project(c_merged_model C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Point this at a llama.cpp source checkout.
# Example:
#   cmake -S . -B build -DLLAMA_CPP_DIR=/path/to/llama.cpp
set(LLAMA_CPP_DIR "" CACHE PATH "Path to llama.cpp source directory")
if (LLAMA_CPP_DIR STREQUAL "")
  message(FATAL_ERROR "Please set -DLLAMA_CPP_DIR=/path/to/llama.cpp")
endif()

# Build llama.cpp as a subproject so this works on Windows/Linux/macOS.
add_subdirectory(${LLAMA_CPP_DIR} llama_cpp_build EXCLUDE_FROM_ALL)

add_executable(merged_cli
  main.c
  merged_model.c
)

# llama.h is typically in the llama.cpp root.
target_include_directories(merged_cli PRIVATE ${LLAMA_CPP_DIR})

target_link_libraries(merged_cli PRIVATE llama)

if (MSVC)
  target_compile_definitions(merged_cli PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

if (NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(merged_cli PRIVATE Threads::Threads)
  target_link_libraries(merged_cli PRIVATE m)
endif()

if (WIN32)
  # Needed by some Windows toolchains for timing APIs.
  target_link_libraries(merged_cli PRIVATE winmm)
endif()

