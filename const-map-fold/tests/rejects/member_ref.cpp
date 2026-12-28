#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; struct S { const int &r; S(const int &x) : r(x) {} void go() { const_cast<int &>(r) = 5; } }; void act() { S(m.at(1)).go(); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
