#include <cstdio>
#include <map>
#include <string>
extern const std::map<int, std::string> shared;
int len(int);
int main() { auto c = shared; c[3] = "x"; std::printf("%s %d %d %zu %zu\n", shared.at(1).c_str(), len(2), (int)shared.count(7), shared.size(), c.size()); }
