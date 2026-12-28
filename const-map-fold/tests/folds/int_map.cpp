// Internal-linkage const map, integer keys, constant and runtime lookups.
#include <map>
const std::map<int, int> table = {{10, 100}, {20, 200}, {30, 300}, {40, 400}, {1000, 7}};

int at_const() { return table.at(20); }
int find_const() { auto it = table.find(30); return it == table.end() ? -1 : it->second; }
int find_missing() { auto it = table.find(31); return it == table.end() ? -1 : it->second; }
bool count_const() { return table.count(1000) != 0; }
int at_missing() { return table.at(31); }           // must still throw
int at_runtime(int k) { return table.at(k); }
int find_runtime(int k) { auto it = table.find(k); return it == table.end() ? -1 : it->second; }
