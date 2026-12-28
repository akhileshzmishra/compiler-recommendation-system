#include <cstdio>
#include <map>
#include <string>
using M = std::map<int, int>;
const M m = {{1, 10}}; template <class T> void f(T k) { const_cast<int &>(m.at(k)) = 5; } void act() { f(1); }
int main() { act(); std::printf("%d %d\n", m.at(1), (int)m.size()); }
