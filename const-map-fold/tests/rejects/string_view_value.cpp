#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>
using M = std::map<int, int>;
const std::map<int, std::string> m = {{1, "abc"}}; int main() { std::string_view s = m.at(1); const_cast<char &>(s[0]) = 88; std::printf("%d\n", m.at(1)[0] == 88); }
