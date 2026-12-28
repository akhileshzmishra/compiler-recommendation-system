#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M m = {{1, 10}}; void act() { (int &)m.find(1)->second = 5; }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
