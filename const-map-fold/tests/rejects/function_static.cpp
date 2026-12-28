#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const M &m0() { static const M m = {{1, 10}}; return m; } int main() { const_cast<int &>(m0().at(1)) = 5; std::printf("%d\n", m0().at(1)); }
