#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
static M m = {{1, 10}, {2, 20}}; void act() { m[1] = 5; }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
