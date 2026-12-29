# Checks the generated LLVM IR with FileCheck. CTest runs this as const-map-fold.ir.
import os

import lit.formats

config.name = "const-map-fold"
config.test_format = lit.formats.ShTest(True)
config.suffixes = [".cpp"]
config.test_source_root = os.path.dirname(__file__)
config.test_exec_root = os.path.join(lit_config.params["build"], "ir-tests")
config.environment["PATH"] = lit_config.params["llvm_tools"] + os.pathsep + config.environment["PATH"]
config.substitutions += [
    ("%mapfold", os.path.join(lit_config.params["build"], "clang++-mapfold") + " -std=c++23 -O2 -S -emit-llvm"),
]
