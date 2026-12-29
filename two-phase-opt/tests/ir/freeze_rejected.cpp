// set() writes to the vector, so it must stay as it is.
// RUN: env AIREC_TRY_ALL=1 AIREC_REPORT=1 %airec %s -o %t.ll 2>&1 | FileCheck %s --check-prefix=REPORT
// RUN: FileCheck %s < %t.ll
#include <vector>
static std::vector<int> v = {11, 22, 33};
void set(int x) { v[1] = x; }
int second() { return v[1]; }

// REPORT: apply: rejected _ZL1v: freeze, it may change: written to in _Z3seti
// CHECK: @llvm.global_ctors = appending global [1 x
// CHECK-LABEL: define {{.*}}@_Z6secondv
// CHECK-NOT: ret i32 22
// CHECK: load i32
