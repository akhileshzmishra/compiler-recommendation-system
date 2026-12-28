#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
struct P { int a, b; }; const std::map<int, P> m = {{1, {2, 3}}}; int main() { std::printf("%d\n", m.at(1).b); }
