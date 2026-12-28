#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; void act() { std::for_each(m.begin(), m.end(), [](const auto &p) { const_cast<int &>(p.second) = 5; }); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
