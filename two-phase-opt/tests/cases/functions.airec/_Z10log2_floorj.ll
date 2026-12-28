declare i32 @llvm.ctlz.i32(i32, i1)
define i32 @candidate(i32 %x) {
  %o = or i32 %x, 1
  %z = call i32 @llvm.ctlz.i32(i32 %o, i1 true)
  %r = xor i32 %z, 31
  ret i32 %r
}
