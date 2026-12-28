#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
enum class E { X = 1, Y = 2 }; bool operator<(E a, E b) { return (int)a > (int)b; } const std::map<E, int> m = {{E::X, 1}, {E::Y, 2}}; int main() { std::printf("%d\n", m.begin()->second); }
