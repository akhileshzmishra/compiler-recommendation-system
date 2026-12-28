#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
extern const M m; const M m = {{1, 10}}; void act() {}
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
