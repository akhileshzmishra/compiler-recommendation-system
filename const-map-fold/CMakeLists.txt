cmake_minimum_required(VERSION 3.20)
project(ConstMapFold LANGUAGES C CXX)
# Configure with -DCMAKE_PREFIX_PATH=/usr/lib/llvm-20 -DCMAKE_CXX_COMPILER=clang++-20
find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG HINTS ${LLVM_DIR}/../clang)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Threads REQUIRED)
# Headers are included by their path from the repository root.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/..)

# Clang provides the LLVM and Clang symbols at load time, so nothing is linked.
add_library(ConstMapFold MODULE
  plugin/Action.cpp
  plugin/AstUtil.cpp
  plugin/Collector.cpp
  plugin/ConstMapFoldPass.cpp
  plugin/Consumer.cpp
  plugin/ImmutabilityChecker.cpp
  plugin/InitReader.cpp
  plugin/MapInfo.cpp
  plugin/Rewriter.cpp)
target_include_directories(ConstMapFold SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
separate_arguments(DEFS NATIVE_COMMAND ${LLVM_DEFINITIONS})
target_compile_definitions(ConstMapFold PRIVATE ${DEFS})
target_compile_options(ConstMapFold PRIVATE -fno-rtti -Wall)
set_target_properties(ConstMapFold PROPERTIES PREFIX "")

# Tools. All of them expect to sit next to ConstMapFold.so in the build folder.
add_executable(clang++-mapfold tools/wrapper.cpp)
add_executable(mapfold_tests tools/run_tests.cpp)
set_target_properties(mapfold_tests PROPERTIES OUTPUT_NAME run_tests)
target_compile_definitions(mapfold_tests PRIVATE MAPFOLD_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(mapfold_tests PRIVATE Threads::Threads)
add_executable(fuzz tools/fuzz.cpp)
add_executable(gen_maps tools/gen_maps.cpp)
foreach(tool clang++-mapfold mapfold_tests fuzz gen_maps)
  target_compile_options(${tool} PRIVATE -Wall -Wextra)
endforeach()
# These load the plugin when they run, so building one of them builds the plugin too.
add_dependencies(clang++-mapfold ConstMapFold)
add_dependencies(mapfold_tests clang++-mapfold)
add_dependencies(fuzz clang++-mapfold)

enable_testing()
include(ProcessorCount)
ProcessorCount(cores)
add_test(NAME const-map-fold.cases COMMAND mapfold_tests) # uses every core
set_tests_properties(const-map-fold.cases PROPERTIES PROCESSORS ${cores})
foreach(seed 1 2 3)
  add_test(NAME const-map-fold.fuzz-${seed} COMMAND fuzz ${seed})
endforeach()

# Checks on the generated IR. lit and FileCheck come with llvm-20-tools.
find_package(Python3 COMPONENTS Interpreter)
find_file(LLVM_LIT NAMES lit.py PATHS ${LLVM_TOOLS_BINARY_DIR}/../build/utils/lit NO_DEFAULT_PATH)
if(Python3_FOUND AND LLVM_LIT)
  add_test(NAME const-map-fold.ir COMMAND Python3::Interpreter ${LLVM_LIT} -v
    -D build=${CMAKE_CURRENT_BINARY_DIR} -D llvm_tools=${LLVM_TOOLS_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests/ir)
else()
  message(STATUS "const-map-fold.ir is skipped: Python 3 or lit was not found")
endif()

# Benchmark: the same source with and without the plugin.
add_custom_command(OUTPUT maps.inc COMMAND gen_maps > maps.inc DEPENDS gen_maps VERBATIM)
find_program(MAPFOLD_CLANGXX NAMES clang++-20 REQUIRED)
foreach(kind plain folded)
  if(kind STREQUAL "plain")
    set(cxx ${MAPFOLD_CLANGXX})
  else()
    set(cxx $<TARGET_FILE:clang++-mapfold>)
  endif()
  add_custom_command(OUTPUT bench_${kind}
    COMMAND ${cxx} -std=c++23 -O2 -I. ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench.cpp -o bench_${kind}
    DEPENDS bench/bench.cpp maps.inc ConstMapFold clang++-mapfold VERBATIM)
endforeach()
add_custom_target(bench DEPENDS bench_plain bench_folded)
