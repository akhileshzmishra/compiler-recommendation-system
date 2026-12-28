#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>
using M = std::map<int, int>;
const M m = {{1, 10}}; M::const_iterator g() { return m.find(1); } int main() { const_cast<int &>(g()->second) = 5; std::printf("%d\n", m.at(1)); }
