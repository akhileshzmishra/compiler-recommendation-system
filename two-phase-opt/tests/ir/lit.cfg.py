# Checks the generated LLVM IR with FileCheck. CTest runs this as two-phase-opt.ir.
import os

import lit.formats

config.name = "two-phase-opt"
config.test_format = lit.formats.ShTest(True)
config.suffixes = [".cpp"]
config.test_source_root = os.path.dirname(__file__)
config.test_exec_root = os.path.join(lit_config.params["build"], "ir-tests")
config.environment["PATH"] = lit_config.params["llvm_tools"] + os.pathsep + config.environment["PATH"]
config.substitutions += [
    ("%airec", os.path.join(lit_config.params["build"], "airec-clang++") + " -std=c++23 -O2 -S -emit-llvm"),
    ("%cases", os.path.join(config.test_source_root, "..", "cases")),
]
