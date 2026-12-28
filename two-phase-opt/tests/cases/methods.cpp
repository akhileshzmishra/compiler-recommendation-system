// The advice counts parameters as they are written. In LLVM IR `this` comes first
// and a string_view takes two places, so the numbers differ.
#include <cstdint>
#include <cstdio>
#include <string_view>

struct Scaler {
  uint32_t Bias;
  __attribute__((noinline)) uint32_t sum(const uint32_t *P, uint32_t N, uint32_t Divisor) const {
    uint32_t S = Bias;
    for (uint32_t I = 0; I < N; I++) S += P[I] / Divisor % (Divisor + 1);
    return S;
  }
};

__attribute__((noinline)) uint32_t hash(std::string_view Text, uint32_t Buckets) {
  uint32_t H = 0;
  for (char C : Text) H = (H * 31 + uint8_t(C)) % Buckets;
  return H;
}

int main() {
  uint32_t A[20];
  for (uint32_t I = 0; I < 20; I++) A[I] = I * 1234567;
  Scaler S{7};
  for (uint32_t D : {1u, 3u, 16u, 1000u}) printf("%u ", S.sum(A, 20, D));
  for (uint32_t B : {1u, 64u, 101u, 4096u}) printf("%u ", hash("the quick brown fox", B));
}
