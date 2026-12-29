// The stored answers for functions.cpp, one check for each kind of change.
// RUN: env AIREC_RECS=%cases/functions.airec/recs.json AIREC_REWRITE_DIR=%cases/functions.airec \
// RUN:   %airec %cases/functions.cpp -o - | FileCheck %s

// table, covering every input: the loop is gone.
// CHECK-LABEL: define {{.*}}@_Z9crc8_byteh
// CHECK-NOT: br
// CHECK: load i8
// CHECK-NEXT: ret i8

// table, covering part of the range: other inputs still run the original.
// CHECK-LABEL: define {{.*}}@_Z8is_primei
// CHECK: icmp ult i32 %{{.*}}, 4096
// CHECK: load i8
// CHECK: urem i32

// rewrite
// CHECK-LABEL: define {{.*}}@_Z6parityj
// CHECK-NOT: br
// CHECK: call {{.*}}i32 @llvm.ctpop.i32
// CHECK: ret i32
// CHECK-LABEL: define {{.*}}@_Z12reverse_bitsj
// CHECK: call i32 @llvm.bitreverse.i32

// specialize: a fast copy behind a check, with the original division kept.
// CHECK-LABEL: define {{.*}}@_Z5blendPhPKhS1_ii(
// CHECK: icmp eq i32 %divisor, 2
// CHECK-DAG: sdiv i32 {{.*}}, %divisor
// CHECK-DAG: call {{.*}}@_Z5blendPhPKhS1_ii.airec.fast
