#include <cstdio>
#include <map>
#include <string>
using M = std::map<int, int>;
const M m = {{1, 10}}; void act() { auto l = [](auto k) { const_cast<int &>(m.at(k)) = 5; }; l(1); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
