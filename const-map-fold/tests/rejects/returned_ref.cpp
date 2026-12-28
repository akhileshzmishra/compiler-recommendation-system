#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; const int &g() { return m.at(1); } void act() { const_cast<int &>(g()) = 5; }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
