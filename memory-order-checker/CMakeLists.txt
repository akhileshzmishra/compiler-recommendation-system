# Builds mocheck, and fetches and builds the GenMC version it was tested with.
#
# Packages on Ubuntu 24.04: g++-14 clang-20 llvm-20-dev libclang-20-dev cmake
# ninja-build git libffi-dev zlib1g-dev libedit-dev libzstd-dev libhwloc-dev
cmake_minimum_required(VERSION 3.28)

# Needs a standard library with C++23's <print>, which GCC has from version 14.
if(NOT CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
  find_program(MOCHECK_GXX NAMES g++-14 REQUIRED)
  set(CMAKE_CXX_COMPILER ${MOCHECK_GXX})
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
project(mocheck LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(MOCHECK_LLVM_PREFIX /usr/lib/llvm-20 CACHE PATH "LLVM 20 installation")
find_package(Clang REQUIRED CONFIG PATHS ${MOCHECK_LLVM_PREFIX} NO_DEFAULT_PATH)
find_package(Threads REQUIRED)
execute_process(
  COMMAND ${MOCHECK_LLVM_PREFIX}/bin/clang -print-resource-dir
  OUTPUT_VARIABLE clang_resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY)

include(ExternalProject)
set(genmc_source ${CMAKE_CURRENT_BINARY_DIR}/genmc-src)
set(genmc_build ${CMAKE_CURRENT_BINARY_DIR}/genmc)
ExternalProject_Add(genmc
  GIT_REPOSITORY https://github.com/MPI-SWS/genmc
  GIT_TAG fab5bba7d9efaf76990227c2f59d62c11c7ea2a3 # v0.20.0
  SOURCE_DIR ${genmc_source}
  BINARY_DIR ${genmc_build}
  CMAKE_ARGS
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
    -DCMAKE_PREFIX_PATH=${MOCHECK_LLVM_PREFIX}
  UPDATE_DISCONNECTED ON
  INSTALL_COMMAND ""
  USES_TERMINAL_BUILD ON)

add_library(mocheck_core STATIC
  src/analysis.cpp
  src/fix_search.cpp
  src/model_checker.cpp
  src/process.cpp
  src/report.cpp
  src/sites.cpp)
# Headers are included by their path from the repository root.
target_include_directories(mocheck_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_include_directories(mocheck_core SYSTEM PUBLIC ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
target_compile_definitions(mocheck_core PRIVATE
  MOCHECK_CLANG_RESOURCE_DIR="${clang_resource_dir}"
  MOCHECK_GENMC="${genmc_build}/bin/genmc"
  MOCHECK_GENMC_INCLUDE="${genmc_source}/lli/runtime-include/c"
  MOCHECK_SHIM_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shim")
target_compile_options(mocheck_core PUBLIC
  -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(mocheck_core PUBLIC clang-cpp LLVM Threads::Threads)

add_executable(mocheck src/main.cpp)
target_link_libraries(mocheck PRIVATE mocheck_core)
add_dependencies(mocheck genmc)

add_executable(run_examples tests/run_examples.cpp)
target_link_libraries(run_examples PRIVATE mocheck_core)
target_compile_definitions(run_examples PRIVATE
  MOCHECK_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples")
add_dependencies(run_examples genmc)

add_executable(compare_herd7 crosscheck/compare_herd7.cpp)
target_link_libraries(compare_herd7 PRIVATE mocheck_core)
add_dependencies(compare_herd7 genmc)

enable_testing()
add_test(NAME memory-order-checker.examples COMMAND run_examples)
set_tests_properties(memory-order-checker.examples PROPERTIES PROCESSORS 2)
