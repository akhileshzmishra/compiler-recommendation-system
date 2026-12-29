// The largest unsigned value, like std::string::npos, is recorded as -1.
// This used to stop a Debug build of the plugin.
// RUN: env AIREC_REQUESTS=%t %airec %s -o /dev/null
// RUN: FileCheck %s < %t
int isZero(unsigned long n) { return n == 0; }
int caller() { return isZero(-1UL); }
// CHECK: "constant_arguments":{"0":{"-1":1}}
// CHECK-SAME: "name":"isZero"
