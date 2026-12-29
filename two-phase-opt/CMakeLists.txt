cmake_minimum_required(VERSION 3.20)
project(TwoPhase LANGUAGES C CXX)
# Configure with -DCMAKE_PREFIX_PATH=/usr/lib/llvm-20
find_package(LLVM REQUIRED CONFIG)
find_package(Clang REQUIRED CONFIG HINTS ${LLVM_DIR}/../clang)
set(CMAKE_CXX_STANDARD 17)
# Headers are included by their path from the repository root.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/..)
# Clang provides the LLVM and Clang symbols at load time; only Z3 is linked.
add_library(TwoPhase MODULE
  plugin/application/AnalysisCopy.cpp
  plugin/application/ApplyPlugin.cpp
  plugin/application/ApplyUtil.cpp
  plugin/application/FreezePass.cpp
  plugin/application/FunctionOptimizer.cpp
  plugin/application/ObjectFreezer.cpp
  plugin/application/RecommendationPass.cpp
  plugin/common/PluginUtil.cpp
  plugin/interpreter/IrInterpreter.cpp
  plugin/proof/PointerTracker.cpp
  plugin/proof/ProofUtil.cpp
  plugin/proof/SymbolicExecutor.cpp
  plugin/recommendation/CallArgumentCollector.cpp
  plugin/recommendation/DeclarationAnnotator.cpp
  plugin/recommendation/RecommendAction.cpp)
target_include_directories(TwoPhase SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS} ${CLANG_INCLUDE_DIRS})
separate_arguments(DEFS NATIVE_COMMAND ${LLVM_DEFINITIONS})
target_compile_definitions(TwoPhase PRIVATE ${DEFS})
target_compile_options(TwoPhase PRIVATE -fno-rtti -Wall)
# z3++.h throws exceptions.
set_source_files_properties(plugin/proof/ProofUtil.cpp plugin/proof/SymbolicExecutor.cpp PROPERTIES COMPILE_OPTIONS "-fexceptions;-frtti")
target_link_libraries(TwoPhase PRIVATE z3)
set_target_properties(TwoPhase PROPERTIES PREFIX "")

# Command line tools and tests. They start Clang as a separate program and link nothing.
find_package(Threads REQUIRED)
function(airec_program NAME SOURCE)
  add_executable(${NAME} ${SOURCE})
  set_target_properties(${NAME} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
  target_include_directories(${NAME} SYSTEM PRIVATE third_party)
  target_compile_definitions(${NAME} PRIVATE AIREC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_options(${NAME} PRIVATE -Wall -Wextra)
  target_link_libraries(${NAME} PRIVATE Threads::Threads)
endfunction()
airec_program(airec-clang++ tools/airec-clangxx.cpp)
airec_program(airec tools/airec.cpp)
airec_program(ask_claude tools/ask_claude.cpp)
airec_program(oss experiment/oss.cpp)
airec_program(ask_all experiment/ask_all.cpp)
airec_program(two_phase_tests tests/run_tests.cpp)
set_target_properties(two_phase_tests PROPERTIES OUTPUT_NAME run_tests)
airec_program(fuzz_tests tests/fuzz_tests.cpp)
airec_program(run_bench bench/run_bench.cpp)
# These load the plugin when they run, so building one of them builds the plugin too.
foreach(NAME airec-clang++ airec oss two_phase_tests fuzz_tests run_bench)
  add_dependencies(${NAME} TwoPhase)
endforeach()

enable_testing()
# Each test already uses four threads.
add_test(NAME two-phase-opt.cases COMMAND two_phase_tests)
add_test(NAME two-phase-opt.fuzz COMMAND fuzz_tests 60)
set_tests_properties(two-phase-opt.cases two-phase-opt.fuzz PROPERTIES PROCESSORS 4)

# Checks on the generated IR. lit and FileCheck come with llvm-20-tools.
find_package(Python3 COMPONENTS Interpreter)
find_file(LLVM_LIT NAMES lit.py PATHS ${LLVM_TOOLS_BINARY_DIR}/../build/utils/lit NO_DEFAULT_PATH)
if(Python3_FOUND AND LLVM_LIT)
  add_test(NAME two-phase-opt.ir COMMAND Python3::Interpreter ${LLVM_LIT} -v
    -D build=${CMAKE_CURRENT_BINARY_DIR} -D llvm_tools=${LLVM_TOOLS_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/tests/ir)
else()
  message(STATUS "two-phase-opt.ir is skipped: Python 3 or lit was not found")
endif()
