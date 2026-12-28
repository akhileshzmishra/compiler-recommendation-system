#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; void f(const M &x) { const_cast<int &>(x.at(1)) = 5; } void act() { f(m); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
