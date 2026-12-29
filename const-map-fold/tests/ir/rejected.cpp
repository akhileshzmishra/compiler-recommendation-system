// The map is not const, so it is still built at start-up and searched.
// RUN: env MAPFOLD_REPORT=1 %mapfold %s -o %t.ll 2>&1 | FileCheck %s --check-prefix=REPORT
// RUN: FileCheck %s < %t.ll
#include <map>
static std::map<int, int> table = {{10, 100}, {20, 200}, {30, 300}};
void put() { table[20] = 1; }
int hit() { return table.at(20); }

// REPORT: 'table' left alone: not const
// CHECK: @llvm.global_ctors = appending global [1 x
// CHECK-LABEL: define {{.*}}@_Z3hitv
// CHECK-NOT: ret i32 200
// CHECK: load ptr
