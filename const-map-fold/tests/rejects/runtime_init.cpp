#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
int seed() { static int n = 3; return n++; } const M m = {{1, seed()}, {2, 20}}; void act() {}
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
