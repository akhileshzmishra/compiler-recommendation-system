// Prints nanoseconds per call for each function in the two test files.
#include <cstdint>
#include <cstdio>
uint8_t crc8_byte(uint8_t);
bool is_prime(int);
uint32_t gray_decode(uint32_t);
uint32_t parity(uint32_t);
uint32_t reverse_bits(uint32_t);
int log2_floor(uint32_t);
uint32_t round_up_pow2(uint32_t);
void blend(uint8_t *__restrict, const uint8_t *__restrict, const uint8_t *__restrict, int, int);
#include <algorithm>
#include <chrono>

template <class F> void t(const char *n, F f)
{
  double best = 1e9;
  for (int r = 0; r < 15; r++)
  {
    auto a = std::chrono::steady_clock::now();
    unsigned s = 0;
    for (unsigned i = 0; i < 200000; i++)
    {
      s += f(i);
      asm volatile("" : "+r"(s)::"memory");
    }
    std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - a;
    best = std::min(best, d.count() / 200000);
  }
  printf("%s %.2f\n", n, best);
}

int main()
{
#define T(f, m) t(#f, [](unsigned i) { return f((i * 2654435761u) m); });
  T(crc8_byte, >> 24)
  T(is_prime, % 4096)
  T(gray_decode, )
  T(parity, )
  T(reverse_bits, )
  T(log2_floor, )
  T(round_up_pow2, >> 1)
  static uint8_t a[1024], b[1024], o[1024];
  t("blend_div2_per_16_pixels", [](unsigned i) {
    if (i % 64 == 0)
    {
      blend(o, a, b, 1024, 2);
    }
    return o[i & 1023];
  });
}
