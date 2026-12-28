#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; template <class T> void f(const T &x) { for (const auto &p : x) const_cast<int &>(p.second) = 5; } void act() { f(m); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
