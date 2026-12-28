define i32 @candidate(i32 %x) {
  %s1 = lshr i32 %x, 1
  %x1 = xor i32 %x, %s1
  %s2 = lshr i32 %x1, 2
  %x2 = xor i32 %x1, %s2
  %s4 = lshr i32 %x2, 4
  %x4 = xor i32 %x2, %s4
  %s8 = lshr i32 %x4, 8
  %x8 = xor i32 %x4, %s8
  %s16 = lshr i32 %x8, 16
  %x16 = xor i32 %x8, %s16
  ret i32 %x16
}
