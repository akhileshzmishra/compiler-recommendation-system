declare i32 @llvm.bitreverse.i32(i32)
define i32 @candidate(i32 %x) {
  %r = call i32 @llvm.bitreverse.i32(i32 %x)
  ret i32 %r
}
