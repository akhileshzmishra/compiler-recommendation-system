// Lookups in a constant map: constant keys fold, a run-time key becomes a switch.
// RUN: %mapfold %s -o - | FileCheck %s
#include <map>
static const std::map<int, int> table = {{10, 100}, {20, 200}, {30, 300}};
int hit() { return table.at(20); }
int miss() { return table.count(31); }
int runtime(int k) { return table.at(k); }

// The map is not built at start-up.
// CHECK-NOT: _GLOBAL__sub_I
// CHECK-LABEL: define {{.*}}@_Z3hitv
// CHECK-NEXT: ret i32 200
// CHECK-LABEL: define {{.*}}@_Z4missv
// CHECK-NEXT: ret i32 0
// CHECK-LABEL: define {{.*}}@_Z7runtimei
// CHECK: switch i32
// CHECK: call void @_ZSt20__throw_out_of_rangePKc
