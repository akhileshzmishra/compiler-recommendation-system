#include <cstdio>
#include <map>
#include <string>
#include <algorithm>
#include <functional>
using M = std::map<int, int>;
const std::map<std::string, int, std::less<>> m = {{"a", 1}}; int main() { std::printf("%d\n", m.at("a")); }
