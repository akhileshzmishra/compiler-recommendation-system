// The example in docs/using-the-plugins.md.
#include <cstdio>
#include <map>
#include <vector>

static const std::vector<int> primes = {2, 3, 5, 7, 11};
static const std::map<int, int> prices = {{10, 100}, {20, 200}, {30, 300}};

int thirdPrime() { return primes[2]; }

int priceOf20() { return prices.at(20); }

int main() { std::printf("%d %d\n", thirdPrime(), priceOf20()); }
