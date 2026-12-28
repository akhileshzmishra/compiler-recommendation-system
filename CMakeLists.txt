# All three tools in one build. Each folder can also be built on its own.
cmake_minimum_required(VERSION 3.28)

# The tools need C++23's <print>, which GCC has from version 14.
if(NOT CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
  find_program(DEFAULT_GXX NAMES g++-14 REQUIRED)
  set(CMAKE_CXX_COMPILER ${DEFAULT_GXX})
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
project(CompilerRecommendationSystem LANGUAGES C CXX)

set(LLVM_PREFIX /usr/lib/llvm-20 CACHE PATH "LLVM and Clang 20 installation")
list(PREPEND CMAKE_PREFIX_PATH ${LLVM_PREFIX})
set(MOCHECK_LLVM_PREFIX ${LLVM_PREFIX})

enable_testing()
add_subdirectory(two-phase-opt)
add_subdirectory(const-map-fold)
add_subdirectory(memory-order-checker)
