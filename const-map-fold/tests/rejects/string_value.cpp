#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const std::map<int, std::string> m = {{1, "abc"}}; int main() { const_cast<char &>(m.at(1)[0]) = 88; std::printf("%s\n", m.at(1).c_str()); }
