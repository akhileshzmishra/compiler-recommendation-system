// The vector never changes, so reading an element becomes a constant.
// RUN: env AIREC_TRY_ALL=1 %airec %s -o - | FileCheck %s
#include <vector>
static const std::vector<int> v = {11, 22, 33};
int second() { return v[1]; }

// The start-up code is gone.
// CHECK-NOT: _GLOBAL__sub_I
// CHECK-LABEL: define {{.*}}@_Z6secondv
// CHECK-NEXT: entry:
// CHECK-NEXT: ret i32 22
