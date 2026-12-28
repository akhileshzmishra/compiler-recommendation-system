declare i32 @llvm.ctpop.i32(i32)
define i32 @candidate(i32 %x) {
  %c = call i32 @llvm.ctpop.i32(i32 %x)
  %r = and i32 %c, 1
  ret i32 %r
}
