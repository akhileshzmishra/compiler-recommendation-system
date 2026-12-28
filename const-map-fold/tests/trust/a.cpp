// Shared through a header-style extern declaration; needs MAPFOLD_TRUST=1.
#include <map>
#include <string>
extern const std::map<int, std::string> shared;
const std::map<int, std::string> shared = {{1, "one"}, {2, "a string longer than fifteen"}};
int len(int k) { return (int)shared.at(k).size(); }
