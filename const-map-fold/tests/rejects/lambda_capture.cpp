#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; void act() { const int &r = m.at(1); [&] { const_cast<int &>(r) = 5; }(); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
