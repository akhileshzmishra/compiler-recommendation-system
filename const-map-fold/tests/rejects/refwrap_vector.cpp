#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>
using M = std::map<int, int>;
const M m = {{1, 10}}; int main() { std::vector<std::reference_wrapper<const int>> v; v.push_back(m.at(1)); const_cast<int &>(v[0].get()) = 5; std::printf("%d\n", m.at(1)); }
