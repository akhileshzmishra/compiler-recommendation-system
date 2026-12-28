#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const std::map<int, int, std::greater<int>> m = {{1, 10}, {2, 20}}; void act() { std::printf("%d ", m.begin()->first); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
