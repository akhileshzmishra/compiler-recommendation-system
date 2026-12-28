#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
enum E { X = 1, Y = 2 }; template <> struct std::less<E> { bool operator()(E a, E b) const { return b < a; } }; const std::map<E, int> m = {{X, 1}, {Y, 2}}; int main() { std::printf("%d\n", m.begin()->second); }
