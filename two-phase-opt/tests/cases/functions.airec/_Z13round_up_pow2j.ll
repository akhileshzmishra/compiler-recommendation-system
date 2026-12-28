declare i32 @llvm.ctlz.i32(i32, i1)
define i32 @candidate(i32 %n) {
  %big = icmp ugt i32 %n, -2147483648
  %small = icmp ult i32 %n, 2
  %m = add i32 %n, -1
  %z = call i32 @llvm.ctlz.i32(i32 %m, i1 false)
  %s = sub i32 32, %z
  %p = shl i32 1, %s
  %a = select i1 %small, i32 1, i32 %p
  %r = select i1 %big, i32 0, i32 %a
  ret i32 %r
}
