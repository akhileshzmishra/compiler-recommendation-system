#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
struct S { static const M m; }; const M S::m = {{1, 10}}; int main() { std::printf("%d\n", S::m.at(1)); }
