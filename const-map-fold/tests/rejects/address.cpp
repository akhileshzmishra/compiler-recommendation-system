#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; const M *p = &m; void act() { const_cast<int &>(p->at(1)) = 5; }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
