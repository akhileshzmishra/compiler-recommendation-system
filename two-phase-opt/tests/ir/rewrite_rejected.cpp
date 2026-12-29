// A wrong rewrite of parity() is refuted and the original loop stays.
// RUN: rm -rf %t && mkdir -p %t
// RUN: cp %cases/functions.airec/* %t/
// RUN: sed 's/, 1$/, 3/' %cases/functions.airec/_Z6parityj.ll > %t/_Z6parityj.ll
// RUN: env AIREC_REPORT=1 AIREC_RECS=%t/recs.json AIREC_REWRITE_DIR=%t \
// RUN:   %airec %cases/functions.cpp -o %t/out.ll 2>&1 | FileCheck %s --check-prefix=REPORT
// RUN: FileCheck %s < %t/out.ll

// REPORT: apply: rejected _Z6parityj: rewrite, wrong for input
// CHECK-LABEL: define {{.*}}@_Z6parityj
// CHECK-NOT: @llvm.ctpop
// CHECK: br i1
// CHECK: ret i32
