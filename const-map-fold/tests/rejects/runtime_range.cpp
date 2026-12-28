#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const std::pair<const int, int> arr[] = {{1, 2}}; const M m(arr, arr + 1); void act() {}
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
