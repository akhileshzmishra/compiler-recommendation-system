// Ordinary functions where the faster form needs an idea, not just folding.
#include <cstdint>
#include <cstdio>
// table: small input range
__attribute__((noinline)) uint8_t crc8_byte(uint8_t b) { for (int i = 0; i < 8; i++) b = (b & 0x80) ? (b << 1) ^ 0x07 : (b << 1); return b; }
__attribute__((noinline)) bool is_prime(int n) { if (n < 2) return false; for (int d = 2; d * d <= n; d++) if (n % d == 0) return false; return true; }
// rewrite: a different algorithm with the same answer for every input
__attribute__((noinline)) uint32_t gray_decode(uint32_t x) { for (uint32_t m = x >> 1; m; m >>= 1) x ^= m; return x; }
__attribute__((noinline)) uint32_t parity(uint32_t x) { uint32_t p = 0; while (x) { p ^= 1; x &= x - 1; } return p; }
__attribute__((noinline)) uint32_t reverse_bits(uint32_t x) { uint32_t r = 0; for (int i = 0; i < 32; i++) { r = (r << 1) | (x & 1); x >>= 1; } return r; }
__attribute__((noinline)) int log2_floor(uint32_t x) { int r = 0; while (x >>= 1) r++; return r; }
__attribute__((noinline)) uint32_t round_up_pow2(uint32_t n) { if (n > 0x80000000u) return 0; uint32_t p = 1; while (p < n) p <<= 1; return p; }
// specialize: one argument value is by far the most common
__attribute__((noinline)) void blend(uint8_t *__restrict out, const uint8_t *__restrict a, const uint8_t *__restrict b, int n, int divisor) {
  for (int i = 0; i < n; i++) out[i] = (a[i] + b[i]) / divisor;
}
int main() {
  uint32_t h = 0, x = 12345;
  for (int i = 0; i < 256; i++) h = h * 31 + crc8_byte(i);
  for (int i = -5; i < 3000; i++) h = h * 31 + is_prime(i);
  for (int i = 0; i < 20000; i++) {
    uint32_t v = i < 100 ? i : i < 200 ? ~0u - (i - 100) : i < 232 ? 1u << (i - 200) : x;
    x = x * 1664525 + 1013904223;
    h = h * 31 + gray_decode(v); h = h * 31 + parity(v); h = h * 31 + reverse_bits(v); h = h * 31 + log2_floor(v); h = h * 31 + round_up_pow2(v);
  }
  uint8_t a[100], b[100], o[100];
  for (int i = 0; i < 100; i++) a[i] = i * 7, b[i] = i * 13;
  for (int d = -3; d < 5; d++) if (d) { blend(o, a, b, 100, d); for (int i = 0; i < 100; i++) h = h * 31 + o[i]; }
  printf("%u\n", h);
}
