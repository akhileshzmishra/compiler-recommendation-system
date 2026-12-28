#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; void w(const int &x) { const_cast<int &>(x) = 5; } void (*volatile fp)(const int &) = w; void act() { fp(m.at(1)); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
